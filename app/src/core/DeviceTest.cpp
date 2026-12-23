#include "core/DeviceTest.h"

#include "core/AudioIO.h"
#include "core/Controller.h"
#include "platform/Win32Util.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>

namespace sm {

static double nowSec() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }

juce::String argValue(const juce::StringArray& a, const juce::String& key, const juce::String& def)
{
    const int i = a.indexOf(key);
    return (i >= 0 && i + 1 < a.size()) ? a[i + 1].unquoted() : def;
}

juce::String findDeviceName(const juce::StringArray& names, const juce::String& part)
{
    if (part.isEmpty()) return {};
    for (auto& n : names) if (n == part) return n;
    for (auto& n : names) if (n.containsIgnoreCase(part)) return n;
    return {};
}

// virtual outputs only: Steam's devices and VB-Cable's "CABLE Input" (never speakers/headphones)
bool isSafeTestOutput(const juce::String& n) { return n.containsIgnoreCase("Steam Streaming") || AudioIO::isCableInput(n); }

// the capture side that hears a virtual output (who must not be listened to by anyone else)
static juce::String loopCaptureFor(const juce::StringArray& inputs, const juce::String& out)
{
    return AudioIO::findLoopCapture(inputs, out);
}

static std::unique_ptr<juce::AudioIODeviceType> makeType(const juce::String& typeName)
{
    for (auto mode : { juce::WASAPIDeviceMode::shared, juce::WASAPIDeviceMode::sharedLowLatency, juce::WASAPIDeviceMode::exclusive }) {
        std::unique_ptr<juce::AudioIODeviceType> t(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(mode));
        if (t != nullptr && (typeName.isEmpty() || t->getTypeName() == typeName)) {
            t->scanForDevices();
            return t;
        }
    }
    return nullptr;
}

static juce::String fmt(double v, int dec = 2) { return juce::String(v, dec); }

static juce::String describeDevice(juce::AudioIODeviceType& t, const juce::String& out, const juce::String& in)
{
    std::unique_ptr<juce::AudioIODevice> d(t.createDevice(out, in));  // created, never opened
    if (d == nullptr) return "  (cannot create)\n";
    juce::String s;
    s << "    rates:";
    for (auto r : d->getAvailableSampleRates()) s << " " << (int) r;
    s << "  buffers:";
    for (auto b : d->getAvailableBufferSizes()) s << " " << b;
    s << "  default buffer " << d->getDefaultBufferSize();
    s << "  in ch " << d->getInputChannelNames().size() << "  out ch " << d->getOutputChannelNames().size() << "\n";
    return s;
}

// ------------------------------------------------------------------ list
static int testList(juce::String& r)
{
    for (auto mode : { juce::WASAPIDeviceMode::shared, juce::WASAPIDeviceMode::sharedLowLatency, juce::WASAPIDeviceMode::exclusive }) {
        std::unique_ptr<juce::AudioIODeviceType> t(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(mode));
        if (t == nullptr) continue;
        t->scanForDevices();
        r << "[" << t->getTypeName() << "]\n";
        // details for the default input and the virtual devices (the ones the tests use)
        const auto ins = t->getDeviceNames(true);
        const int defIn = t->getDefaultDeviceIndex(true);
        for (int i = 0; i < ins.size(); ++i) {
            r << "  in : " << ins[i] << (i == defIn ? "   <- Windows default" : "") << "\n";
            if (i == defIn || AudioIO::isVirtualDevice(ins[i])) r << describeDevice(*t, {}, ins[i]);
        }
        for (auto& n : t->getDeviceNames(false)) {
            r << "  out: " << n << "\n";
            if (AudioIO::isVirtualDevice(n)) r << describeDevice(*t, n, {});
        }
    }
    return 0;
}

// ------------------------------------------------------------------ loop: virtual output -> virtual input
namespace {

constexpr double kClickStart = 0.5, kClickEvery = 0.4, kSineStart = 5.0, kSineHz = 997.0, kSineAmp = 0.25;
constexpr int kClicks = 10, kBurst = 48;

float burst(int j) { return 0.6f * 0.5f * (1.0f - std::cos(2.0f * 3.14159265f * (float) j / (float) (kBurst - 1))); }
int crossIndex() { for (int j = 0; j < kBurst; ++j) if (burst(j) > 0.2f) return j; return 0; }

struct TimingStats {
    std::atomic<juce::int64> callbacks { 0 };
    std::atomic<float> maxIntervalMs { 0.0f }, maxCallbackMs { 0.0f };
    std::atomic<int> late { 0 };
    double last = 0.0, periodMs = 10.0;

    void begin(double rate, int bs) { periodMs = 1000.0 * bs / std::max(1.0, rate); last = 0.0; }
    void tick(double t, double end)
    {
        if (last > 0.0) {
            const float iv = (float) ((t - last) * 1000.0);
            if (iv > maxIntervalMs.load()) maxIntervalMs.store(iv);
            if (iv > 2.0 * periodMs + 1.0) late.fetch_add(1);
        }
        const float cb = (float) ((end - t) * 1000.0);
        if (cb > maxCallbackMs.load()) maxCallbackMs.store(cb);
        last = t;
        callbacks.fetch_add(1);
    }
};

struct LoopRender : juce::AudioIODeviceCallback {
    double sineLen = 30.0;
    double rate = 48000.0;
    juce::int64 pos = 0;
    std::array<std::atomic<double>, kClicks> emit {};
    TimingStats st;

    void audioDeviceAboutToStart(juce::AudioIODevice* d) override
    {
        rate = d->getCurrentSampleRate();
        pos = 0;
        st.begin(rate, d->getCurrentBufferSizeSamples());
    }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* out, int numOut, int n,
                                          const juce::AudioIODeviceCallbackContext&) override
    {
        const double t = nowSec();
        const int cross = crossIndex();
        for (int i = 0; i < n; ++i) {
            const juce::int64 s = pos + i;
            const double ts = (double) s / rate;
            float v = 0.0f;
            if (ts >= kClickStart && ts < kClickStart + kClicks * kClickEvery) {
                const int k = (int) ((ts - kClickStart) / kClickEvery);
                const juce::int64 start = (juce::int64) std::llround((kClickStart + k * kClickEvery) * rate);
                const int j = (int) (s - start);
                if (k < kClicks && j >= 0 && j < kBurst) {
                    v = burst(j);
                    if (j == cross) emit[(size_t) k].store(t + (double) i / rate);
                }
            }
            if (ts >= kSineStart && ts < kSineStart + sineLen) {
                const double u = ts - kSineStart;
                const double fade = std::min({ 1.0, u / 0.005, (sineLen - u) / 0.005 });
                v += (float) (kSineAmp * fade * std::sin(2.0 * juce::MathConstants<double>::pi * kSineHz * u));
            }
            for (int c = 0; c < numOut; ++c) if (out[c] != nullptr) out[c][i] = v;
        }
        pos += n;
        st.tick(t, nowSec());
    }
};

struct LoopCapture : juce::AudioIODeviceCallback {
    double rate = 48000.0;
    std::vector<float> c0, c1;
    std::vector<juce::int64> blockEnd;
    std::vector<double> blockTime;
    std::atomic<juce::int64> written { 0 };
    std::atomic<int> blocks { 0 };
    int chans = 0;
    TimingStats st;

    void allocate(juce::int64 samples, int maxBlocks)
    {
        c0.assign((size_t) samples, 0.0f);
        c1.assign((size_t) samples, 0.0f);
        blockEnd.assign((size_t) maxBlocks, 0);
        blockTime.assign((size_t) maxBlocks, 0.0);
    }
    void audioDeviceAboutToStart(juce::AudioIODevice* d) override
    {
        rate = d->getCurrentSampleRate();
        chans = d->getActiveInputChannels().countNumberOfSetBits();
        st.begin(rate, d->getCurrentBufferSizeSamples());
    }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n,
                                          const juce::AudioIODeviceCallbackContext&) override
    {
        const double t = nowSec();
        for (int c = 0; c < numOut; ++c) if (out[c] != nullptr) juce::FloatVectorOperations::clear(out[c], n);
        const juce::int64 w = written.load();
        const int b = blocks.load();
        if (w + n <= (juce::int64) c0.size() && b < (int) blockEnd.size()) {
            for (int i = 0; i < n; ++i) {
                c0[(size_t) (w + i)] = numIn > 0 && in[0] != nullptr ? in[0][i] : 0.0f;
                c1[(size_t) (w + i)] = numIn > 1 && in[1] != nullptr ? in[1][i] : c0[(size_t) (w + i)];
            }
            blockEnd[(size_t) b] = w + n;
            blockTime[(size_t) b] = t;
            written.store(w + n);
            blocks.store(b + 1);
        }
        st.tick(t, nowSec());
    }

    double timeOf(juce::int64 i) const
    {
        const int nb = blocks.load();
        // binary search: first block whose end > i
        int lo = 0, hi = nb - 1;
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (blockEnd[(size_t) mid] > i) hi = mid; else lo = mid + 1;
        }
        return blockTime[(size_t) lo] - (double) (blockEnd[(size_t) lo] - 1 - i) / rate;
    }
};

}  // namespace

static int testLoop(const juce::StringArray& args, juce::String& r)
{
    const auto typeName = argValue(args, "--type", "Windows Audio");
    auto type = makeType(typeName);
    if (type == nullptr) { r << "no WASAPI type " << typeName << "\n"; return 2; }
    // defaults: a virtual output (CABLE Input, else Steam) and the capture that hears it
    const auto outArg = argValue(args, "--out", {}), inArg = argValue(args, "--in", {});
    const auto outName = outArg.isNotEmpty() ? findDeviceName(type->getDeviceNames(false), outArg)
                                             : AudioIO::chooseTestOutput(type->getDeviceNames(false));
    const auto inName = inArg.isNotEmpty() ? findDeviceName(type->getDeviceNames(true), inArg)
                                           : AudioIO::findLoopCapture(type->getDeviceNames(true), outName);
    const double seconds = juce::jlimit(2.0, 120.0, argValue(args, "--seconds", "30").getDoubleValue());
    const int wantBuffer = argValue(args, "--buffer", "0").getIntValue();

    r << "type=" << type->getTypeName() << "\nout=" << outName << "\nin=" << inName << "\n";
    if (outName.isEmpty() || inName.isEmpty()) { r << "device not found\n"; return 2; }
    if (!isSafeTestOutput(outName) || !AudioIO::isLoopbackPair(outName, inName)) {
        r << "REFUSED: test tones go only into a virtual loop (Steam mic or CABLE Input -> its own capture)\n";
        return 2;
    }

    const auto listeners = win::activeSessionsOnEndpoint(inName, true);
    const auto renderers = win::activeSessionsOnEndpoint(outName, false);
    r << "other active capture sessions on input: " << (listeners.isEmpty() ? "none" : listeners.joinIntoString(", ")) << "\n";
    r << "other active render sessions on output: " << (renderers.isEmpty() ? "none" : renderers.joinIntoString(", ")) << "\n";
    if (!listeners.isEmpty()) { r << "REFUSED: another program is listening to " << inName << "\n"; return 3; }

    LoopRender ren;
    ren.sineLen = seconds;
    LoopCapture cap;
    const double total = kSineStart + seconds + 1.5;
    cap.allocate((juce::int64) (total * 96000.0), 400000);  // room for up to 96 kHz

    std::unique_ptr<juce::AudioIODevice> outDev(type->createDevice(outName, {}));
    std::unique_ptr<juce::AudioIODevice> inDev(type->createDevice({}, inName));
    if (outDev == nullptr || inDev == nullptr) { r << "cannot create devices\n"; return 4; }

    const double wantRate = argValue(args, "--rate", "48000").getDoubleValue();
    auto pickRate = [wantRate](juce::AudioIODevice& d) {
        for (double x : d.getAvailableSampleRates()) if (std::abs(x - wantRate) < 1.0) return x;
        for (double x : d.getAvailableSampleRates()) if (std::abs(x - 48000.0) < 1.0) return x;
        return d.getAvailableSampleRates().isEmpty() ? 0.0 : d.getAvailableSampleRates()[0];
    };
    auto pickBuf = [wantBuffer](juce::AudioIODevice& d) {
        if (wantBuffer <= 0) return d.getDefaultBufferSize();
        for (int b : d.getAvailableBufferSizes()) if (b >= wantBuffer) return b;
        return d.getDefaultBufferSize();
    };
    juce::BigInteger outCh, inCh;
    outCh.setRange(0, juce::jmin(2, outDev->getOutputChannelNames().size()), true);
    inCh.setRange(0, juce::jmin(2, inDev->getInputChannelNames().size()), true);

    auto e1 = inDev->open(inCh, {}, pickRate(*inDev), pickBuf(*inDev));
    if (e1.isNotEmpty()) { r << "capture open failed: " << e1 << "\n"; return 4; }
    auto e2 = outDev->open({}, outCh, pickRate(*outDev), pickBuf(*outDev));
    if (e2.isNotEmpty()) { r << "render open failed: " << e2 << "\n"; inDev->close(); return 4; }

    inDev->start(&cap);
    juce::Thread::sleep(300);
    outDev->start(&ren);
    const double t0 = nowSec();
    while (nowSec() - t0 < total) juce::Thread::sleep(50);
    outDev->stop();
    juce::Thread::sleep(200);
    inDev->stop();

    r << "render: rate=" << outDev->getCurrentSampleRate() << " buffer=" << outDev->getCurrentBufferSizeSamples()
      << " bits=" << outDev->getCurrentBitDepth() << " ch=" << outCh.countNumberOfSetBits()
      << " outLatency=" << outDev->getOutputLatencyInSamples() << " samples\n";
    r << "capture: rate=" << inDev->getCurrentSampleRate() << " buffer=" << inDev->getCurrentBufferSizeSamples()
      << " bits=" << inDev->getCurrentBitDepth() << " ch=" << inCh.countNumberOfSetBits()
      << " inLatency=" << inDev->getInputLatencyInSamples() << " samples xruns=" << inDev->getXRunCount() << "\n";
    r << "render callbacks=" << (int) ren.st.callbacks.load() << " maxInterval=" << fmt(ren.st.maxIntervalMs.load()) << " ms (period "
      << fmt(ren.st.periodMs) << ") late=" << ren.st.late.load() << "\n";
    r << "capture callbacks=" << (int) cap.st.callbacks.load() << " maxInterval=" << fmt(cap.st.maxIntervalMs.load()) << " ms (period "
      << fmt(cap.st.periodMs) << ") late=" << cap.st.late.load() << "\n";

    outDev->close();
    inDev->close();

    // ---- analysis (in memory only)
    const juce::int64 N = cap.written.load();
    const double cr = cap.rate;
    float peak = 0.0f;
    const juce::int64 clickEnd = std::min(N, (juce::int64) ((kSineStart - 0.2 + 0.5) * cr));
    for (juce::int64 i = 0; i < clickEnd; ++i) peak = std::max(peak, std::abs(cap.c0[(size_t) i]));
    r << "capture: samples=" << (int) N << " clickRegionPeak=" << fmt(peak, 3) << " (sent 0.600)\n";

    // optional: keep the looped-back TEST TONE for inspection (this input carries only our own
    // tones - the microphone is never recorded)
    const auto dump = argValue(args, "--dump");
    if (dump.isNotEmpty()) {
        juce::WavAudioFormat wav;
        const juce::File df(dump);
        df.deleteFile();
        std::unique_ptr<juce::OutputStream> os(df.createOutputStream().release());
        if (os != nullptr)
            if (auto wr = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}.withSampleRate(cr).withNumChannels(1).withBitsPerSample(24))) {
                const float* chans[1] = { cap.c0.data() };
                wr->writeFromFloatArrays(chans, 1, (int) N);
            }
        juce::String ts;
        for (int k = 0; k < kClicks; ++k) ts << " " << juce::String(ren.emit[(size_t) k].load() - cap.blockTime[0], 4);
        r << "dump=" << dump << " firstCaptureBlockTime=0, click emit times (s):" << ts << "\n";
        juce::String bt;
        for (int b = 1; b < juce::jmin(cap.blocks.load(), 4000); ++b)
            if (cap.blockTime[(size_t) b] - cap.blockTime[(size_t) b - 1] > 0.015)
                bt << " [" << b << "@" << juce::String(cap.blockTime[(size_t) b] - cap.blockTime[0], 3) << "s +"
                   << juce::String(1000.0 * (cap.blockTime[(size_t) b] - cap.blockTime[(size_t) b - 1]), 1) << "ms]";
        r << "capture gaps >15ms:" << bt << "\n";
    }

    juce::Array<double> lat;
    if (peak > 0.02f) {
        const float thr = 0.2f * peak / 0.6f;  // same crossing point as the sent pulse
        juce::int64 i = 0;
        while (i < clickEnd) {
            if (std::abs(cap.c0[(size_t) i]) > thr) {
                const double td = cap.timeOf(i);
                double best = 1e9;
                for (int k = 0; k < kClicks; ++k) {
                    const double te = ren.emit[(size_t) k].load();
                    if (te > 0.0 && td - te > -0.005 && td - te < 1.0) best = std::min(best, (td - te) * 1000.0);
                }
                if (best < 1e8) lat.add(best);
                i += (juce::int64) (0.2 * cr);
            } else {
                ++i;
            }
        }
    }
    if (lat.isEmpty()) {
        r << "RESULT loop=NO (clicks did not come back)\n";
        return 1;
    }
    std::sort(lat.begin(), lat.end());
    r << "clicks back " << lat.size() << "/" << kClicks << "  round trip ms: median=" << fmt(lat[lat.size() / 2])
      << " min=" << fmt(lat.getFirst()) << " max=" << fmt(lat.getLast()) << "\n";

    // sine region
    juce::int64 onset = -1;
    for (juce::int64 i = (juce::int64) ((kSineStart - 0.2) * cr); i < N; ++i)
        if (std::abs(cap.c0[(size_t) i]) > 0.02f) { onset = i; break; }
    if (onset < 0) { r << "sine did not come back\n"; return 1; }
    const juce::int64 a = onset + (juce::int64) (0.5 * cr), b = std::min(N, onset + (juce::int64) ((seconds - 0.5) * cr));
    double s0 = 0, s1 = 0;
    for (juce::int64 i = a; i < b; ++i) { s0 += (double) cap.c0[(size_t) i] * cap.c0[(size_t) i]; s1 += (double) cap.c1[(size_t) i] * cap.c1[(size_t) i]; }
    const double rms0 = std::sqrt(s0 / std::max<juce::int64>(1, b - a)), rms1 = std::sqrt(s1 / std::max<juce::int64>(1, b - a));
    const double ref = kSineAmp / std::sqrt(2.0);
    r << "level: L " << fmt(20.0 * std::log10(rms0 / ref + 1e-12)) << " dB, R " << fmt(20.0 * std::log10(rms1 / ref + 1e-12))
      << " dB (vs sent)\n";

    // glitches: a clean sine satisfies x[n] = 2cos(w) x[n-1] - x[n-2]; dropouts/repeats break it
    const double w = 2.0 * juce::MathConstants<double>::pi * kSineHz / cr, k2 = 2.0 * std::cos(w);
    const double thr = 0.15 * rms0 * std::sqrt(2.0);
    int events = 0, zeroRuns = 0, run = 0;
    double maxRes = 0.0;
    juce::int64 lastEvent = -1000000;
    for (juce::int64 i = a + 2; i < b; ++i) {
        const double x = cap.c0[(size_t) i], res = std::abs(x - k2 * cap.c0[(size_t) (i - 1)] + cap.c0[(size_t) (i - 2)]);
        maxRes = std::max(maxRes, res);
        if (res > thr && i - lastEvent > (juce::int64) (0.01 * cr)) { ++events; lastEvent = i; }
        run = x == 0.0 ? run + 1 : 0;
        if (run == 32) ++zeroRuns;
    }
    r << "sine " << fmt((double) (b - a) / cr, 1) << " s: glitches=" << events << " zeroRuns=" << zeroRuns
      << " maxResidual=" << fmt(maxRes / (rms0 * std::sqrt(2.0)), 4) << " of amplitude\n";

    const auto after = win::activeSessionsOnEndpoint(inName, true);
    r << "other capture sessions after test: " << (after.isEmpty() ? "none" : after.joinIntoString(", ")) << "\n";
    r << "RESULT loop=YES\n";
    return 0;
}

// ------------------------------------------------------------------ engine with the real microphone
static int testEngine(const juce::StringArray& args, juce::String& r)
{
    const auto typeName = argValue(args, "--type", "Windows Audio");
    const double seconds = juce::jlimit(2.0, 120.0, argValue(args, "--seconds", "30").getDoubleValue());
    const int buffer = argValue(args, "--buffer", "0").getIntValue();

    SingEngine engine;
    AudioIO io(engine);
    AppSettings s;
    s.deviceType = typeName;
    // defaults: the microphone the app picks (Windows default, not virtual) and a virtual output
    const auto micArg = argValue(args, "--mic", {}), outArg = argValue(args, "--out", {});
    s.outputName = outArg.isNotEmpty() ? findDeviceName(io.outputNames(typeName), outArg) : AudioIO::chooseTestOutput(io.outputNames(typeName));
    s.inputName = micArg.isNotEmpty() ? findDeviceName(io.inputNames(typeName), micArg)
                                      : AudioIO::chooseMicrophone(io.inputNames(typeName), io.defaultInputName(), s.outputName);
    s.monitorName = {};
    route::setBusDevice(s, BusA2, {});   // no real headphones / speakers in a test (A1 and A2 off)
    s.bufferSize = buffer;
    if (args.contains("--harmony")) {   // both harmony voices on (3rd above left, 5th above right), C major
        s.tune.key = 0;
        s.tune.scale = singdsp::Scale::Major;
        singdsp::applyScale(s.tune);
        s.harmony = true;
        s.harmonyVoices[0] = { true, 2, -9.0f, -1.0f };
        s.harmonyVoices[1] = { true, 4, -9.0f, 1.0f };
    }
    r << "type=" << typeName << "\nmic=" << s.inputName << "\nout=" << s.outputName << "\nwanted buffer=" << buffer
      << "\nharmony=" << (s.harmony ? "2 voices" : "off") << "\n";
    if (s.inputName.isEmpty() || s.outputName.isEmpty()) { r << "device not found\n"; return 2; }
    if (!isSafeTestOutput(s.outputName)) { r << "REFUSED: output must be a virtual device\n"; return 2; }
    const auto loopCap = loopCaptureFor(io.inputNames(typeName), s.outputName);
    if (loopCap.isNotEmpty()) {
        const auto listeners = win::activeSessionsOnEndpoint(loopCap, true);
        r << "other active capture sessions on " << loopCap << ": " << (listeners.isEmpty() ? "none" : listeners.joinIntoString(", ")) << "\n";
        if (!listeners.isEmpty()) { r << "REFUSED: someone is listening (the microphone would reach them)\n"; return 3; }
    }

    // optional: watch the loop capture side (levels and timing only, nothing stored)
    struct Watch : juce::AudioIODeviceCallback {
        TimingStats st;
        std::atomic<juce::int64> samples { 0 };
        std::atomic<int> zeroRunsWithSignal { 0 }, zeroRunsAfterLoud { 0 };
        std::atomic<float> peak { 0.0f };
        double sumSq = 0.0; int run = 0; bool seen = false; int sinceLoud = 1 << 30;
        void audioDeviceAboutToStart(juce::AudioIODevice* d) override { st.begin(d->getCurrentSampleRate(), d->getCurrentBufferSizeSamples()); }
        void audioDeviceStopped() override {}
        void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n,
                                              const juce::AudioIODeviceCallbackContext&) override
        {
            const double t = nowSec();
            for (int c = 0; c < numOut; ++c) if (out[c] != nullptr) juce::FloatVectorOperations::clear(out[c], n);
            if (numIn > 0 && in[0] != nullptr)
                for (int i = 0; i < n; ++i) {
                    const float x = in[0][i];
                    sumSq += (double) x * x;
                    if (std::abs(x) > peak.load()) peak.store(std::abs(x));
                    if (x != 0.0f) seen = true;
                    run = x == 0.0f ? run + 1 : 0;
                    sinceLoud = std::abs(x) > 1.0e-3f ? 0 : sinceLoud + 1;  // -60 dBFS
                    if (seen && run == 48) zeroRunsWithSignal.fetch_add(1);  // 1 ms of exact silence (also quiet gate tails)
                    if (run == 48 && sinceLoud <= 48 + 96) zeroRunsAfterLoud.fetch_add(1);  // silence right after real signal = dropout suspect
                }
            samples.fetch_add(n);
            st.tick(t, nowSec());
        }
    } watch;
    std::unique_ptr<juce::AudioIODeviceType> watchType;
    std::unique_ptr<juce::AudioIODevice> watchDev;
    if (args.contains("--watch") && loopCap.isNotEmpty()) {
        watchType = makeType(typeName);
        watchDev.reset(watchType->createDevice({}, loopCap));
        juce::BigInteger ch;
        ch.setBit(0);
        if (watchDev != nullptr && watchDev->open(ch, {}, 48000.0, watchDev->getDefaultBufferSize()).isEmpty()) watchDev->start(&watch);
        else watchDev.reset();
    }

    // exclusive mode would take the microphone away from Discord / Sonar: only when nobody uses it
    const auto micUsers = win::activeSessionsOnEndpoint(s.inputName, true);
    r << "other programs using the mic: " << (micUsers.isEmpty() ? "none" : micUsers.joinIntoString(", ")) << "\n";
    if (typeName.containsIgnoreCase("Exclusive") && !micUsers.isEmpty()) {
        r << "REFUSED: exclusive mode would cut the microphone off from those programs\n";
        return 3;
    }

    engine.applySettings(s);
    engine.setMode(argValue(args, "--mode", "sing") == "talk" ? Mode::Talk : Mode::Sing);
    const auto err = io.open(s);
    if (err.isNotEmpty()) { r << "open error: " << err << "\n"; io.close(); return 4; }

    juce::Array<float> levels;
    const double t0 = nowSec();
    bool duckDone = false;
    while (nowSec() - t0 < seconds) {
        juce::Thread::sleep(100);
        const float pk = engine.micPeak();
        levels.add(pk > 1.0e-6f ? 20.0f * std::log10(pk) : -120.0f);
        if (!duckDone && nowSec() - t0 > 0.6) {   // same call and timing as the app (Controller, ~0.5 s after open)
            duckDone = true;
            juce::String dlog;
            const int n = win::excludeOwnSessionsFromDucking(juce::StringArray { s.outputName }, dlog);
            r << "ducking opt-out (this thread, not the audio callback): accepted=" << n << "\n" << dlog;
        }
    }
    const auto st = io.status();
    const auto cs = io.callbackStats();
    io.close();
    if (watchDev != nullptr) {
        watchDev->stop();
        const auto ns = watch.samples.load();
        r << "watch " << loopCap << ": rate=" << watchDev->getCurrentSampleRate() << " buffer=" << watchDev->getCurrentBufferSizeSamples()
          << " callbacks=" << (int) watch.st.callbacks.load() << " maxInterval=" << fmt(watch.st.maxIntervalMs.load()) << " ms late="
          << watch.st.late.load() << " xruns=" << watchDev->getXRunCount() << " peak=" << fmt(20.0 * std::log10(watch.peak.load() + 1e-9), 1)
          << " dBFS rms=" << fmt(10.0 * std::log10(watch.sumSq / std::max<juce::int64>(1, ns) + 1e-18), 1)
          << " dBFS 1ms-silence-gaps-after-signal=" << watch.zeroRunsWithSignal.load() << " gaps-right-after-loud(>-60dBFS)=" << watch.zeroRunsAfterLoud.load() << " (levels only, nothing stored)\n";
        watchDev->close();
    }

    std::sort(levels.begin(), levels.end());
    const double expected = seconds * 1000.0 / juce::jmax(0.001, cs.periodMs);
    r << "opened: mode=" << cs.typeName << " rate=" << st.sampleRate << " buffer=" << st.bufferSize << " ("
      << fmt(cs.periodMs) << " ms) bits=" << cs.bitDepth << " in ch=" << cs.inputChannels << " out ch=" << cs.outputChannels
      << " inLatency=" << st.inputLatency << " outLatency=" << st.outputLatency << " samples\n";
    r << "callbacks=" << (int) cs.callbacks << " (expected ~" << juce::roundToInt(expected) << ")"
      << " worstCallback=" << fmt(cs.maxCallbackMs, 3) << " ms (" << fmt(100.0 * cs.maxCallbackMs / juce::jmax(0.001, cs.periodMs), 1)
      << "% of period) maxInterval=" << fmt(cs.maxIntervalMs) << " ms late(underrun suspects)=" << cs.lateCallbacks
      << " inputXruns(overrun/discontinuity)=" << cs.inputXruns << " nonFinite=" << engine.nonFiniteCount() << "\n";
    if (!levels.isEmpty())
        r << "mic peak dBFS (not stored): median=" << fmt(levels[levels.size() / 2], 1) << " max=" << fmt(levels.getLast(), 1) << "\n";
    r << "processing latency=" << engine.latencySamples() << " samples\n";
    return 0;
}

// ------------------------------------------------------------------ missing devices
static int testMissing(const juce::StringArray& args, juce::String& r)
{
    const juce::File dir(argValue(args, "--dir", juce::File::getSpecialLocation(juce::File::tempDirectory).getFullPathName()));
    int fails = 0;
    for (int c = 0; c < 2; ++c) {
        const auto f = dir.getChildFile(c == 0 ? "missing_both.json" : "missing_output.json");
        AppSettings s;
        s.firstRunDone = true;
        s.inputName = c == 0 ? K("없는 마이크 (test)") : juce::String();
        s.outputName = K("없는 장치 (test)");
        s.captureName = K("없는 캡처 (test)");
        s.monitorName = K("없는 헤드폰 (test)");
        s.saveTo(f);

        Controller ctl(true, f);   // c == 1: microphone name empty -> auto-filled with the Windows default mic
        ctl.openDevices();
        const auto st = ctl.deviceStatus();
        const bool missing = ctl.devicesMissing();
        r << "case " << (c == 0 ? "mic+out missing" : "out missing") << ": mic='" << ctl.settings().inputName << "' mainOpen="
          << (int) st.mainOpen << " hasOutput=" << (int) st.hasOutput << " error='" << st.mainError << "' monitorOpen="
          << (int) st.monitorOpen << " monitorError='" << st.monitorError << "' devicesMissing=" << (int) missing
          << " -> app opens setup=" << (int) (missing || !ctl.settings().firstRunDone) << "\n";
        if (!missing || st.hasOutput || st.monitorOpen) ++fails;
    }
    r << (fails == 0 ? "RESULT missing=PASS\n" : "RESULT missing=FAIL\n");
    return fails == 0 ? 0 : 1;
}

// ------------------------------------------------------------------ settings persistence
static int testSettings(const juce::StringArray& args, juce::String& r)
{
    const auto f = AppSettings::defaultFile();
    const bool existed = f.existsAsFile();
    const juce::MemoryBlock original = [&] { juce::MemoryBlock m; if (existed) f.loadFileAsData(m); return m; }();
    r << "file=" << f.getFullPathName() << " existedBefore=" << (int) existed << "\n";

    {
        Controller c(false, f);
        c.settings().reverb = 0.37f;
        c.settings().tune.retuneSpeed = 33.0f;
        c.settings().singKey = { 0x77, 0 };  // F8
        c.settings().tune.transpose = 2;
        c.settingsChanged();
    }  // destructor saves the pending change
    const bool written = f.existsAsFile();
    const auto text = written ? f.loadFileAsString() : juce::String();

    bool restored = false;
    {
        Controller c(false, f);
        const auto& s = c.settings();
        restored = std::abs(s.reverb - 0.37f) < 1e-4f && std::abs(s.tune.retuneSpeed - 33.0f) < 1e-4f && s.singKey.vk == 0x77
                   && s.tune.transpose == 2;
        r << "written=" << (int) written << " bytes=" << text.length() << " reloaded reverb=" << s.reverb << " retune="
          << s.tune.retuneSpeed << " singKey=" << hotkeyToText(s.singKey) << " transpose=" << s.tune.transpose << "\n";
    }

    // put the user's file back exactly as it was
    bool back = false;
    if (args.contains("--keep")) back = true;  // caller inspects the file and restores it
    else if (existed) back = f.replaceWithData(original.getData(), original.getSize());
    else back = f.moveToTrash();
    r << "original restored=" << (int) back << (existed ? " (bytes rewritten)" : " (test file moved to recycle bin)") << "\n";
    r << (written && restored && back ? "RESULT settings=PASS\n" : "RESULT settings=FAIL\n");
    return written && restored && back ? 0 : 1;
}

int runDeviceTest(const juce::StringArray& args, juce::String& report)
{
    const auto what = argValue(args, "--devicetest");
    if (what == "list") return testList(report);
    if (what == "loop") return testLoop(args, report);
    if (what == "engine") return testEngine(args, report);
    if (what == "missing") return testMissing(args, report);
    if (what == "settings") return testSettings(args, report);
    report << "usage: --devicetest list|loop|engine|missing|settings|latency|shell [options]\n";
    return 2;
}

}  // namespace sm
