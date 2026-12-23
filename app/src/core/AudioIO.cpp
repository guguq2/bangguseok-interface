#include "core/AudioIO.h"

namespace sm {

static double nowSec() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }

// ------------------------------------------------------------------ callbacks
struct AudioIO::MainCallback : public juce::AudioIODeviceCallback {
    explicit MainCallback(SingEngine& e) : engine(e) {}

    void audioDeviceAboutToStart(juce::AudioIODevice* d) override
    {
        const double sr = d->getCurrentSampleRate();
        const int bs = d->getCurrentBufferSizeSamples();
        engine.prepare(sr, juce::jmax(bs, 64));
        scratchL.assign((size_t) juce::jmax(bs, 4096), 0.0f);
        scratchR.assign((size_t) juce::jmax(bs, 4096), 0.0f);
        mainRate.store(sr);
        mainBlock.store(bs);
        for (int k = 0; k < kRouteBuses; ++k) {
            const double slr = slaveRate[k].load();
            if (slr > 0) engine.busBridge(k).configure(sr, slr, targetFor(bs, slaveBlock[k].load()));
        }
        callbacks.store(0);
        maxCallbackMs.store(0.0f);
        maxIntervalMs.store(0.0f);
        lateCallbacks.store(0);
        lastStart = 0.0;
        periodMs = 1000.0 * bs / juce::jmax(1.0, sr);
    }

    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut,
                                          int n, const juce::AudioIODeviceCallbackContext& ctx) override
    {
        const double t = nowSec();
        process(in, numIn, out, numOut, n, ctx, t);

        // ---- timing stats (atomics only)
        const double end = nowSec();
        const float cbMs = (float) ((end - t) * 1000.0);
        if (cbMs > maxCallbackMs.load(std::memory_order_relaxed)) maxCallbackMs.store(cbMs, std::memory_order_relaxed);
        if (lastStart > 0.0) {
            const float iv = (float) ((t - lastStart) * 1000.0);
            if (iv > maxIntervalMs.load(std::memory_order_relaxed)) maxIntervalMs.store(iv, std::memory_order_relaxed);
            // a gap of two whole periods means the device had to play something we did not deliver in time
            if (iv > 2.0 * periodMs + 1.0) lateCallbacks.fetch_add(1, std::memory_order_relaxed);
        }
        lastStart = t;
        callbacks.fetch_add(1, std::memory_order_relaxed);
    }

    void process(const float* const* in, int numIn, float* const* out, int numOut, int n,
                 const juce::AudioIODeviceCallbackContext&, double t)
    {
        const float* mic = (numIn > 0 && in != nullptr) ? in[0] : nullptr;
        const bool scratch = numOut <= 0 || out == nullptr || out[0] == nullptr || n > (int) scratchL.size();
        float* l = scratch ? scratchL.data() : out[0];
        float* r = scratch ? scratchR.data() : (numOut > 1 && out[1] != nullptr ? out[1] : nullptr);
        if (scratch && n > (int) scratchL.size()) {
            for (int c = 0; c < numOut; ++c) if (out[c]) juce::FloatVectorOperations::clear(out[c], n);
            return;  // cannot happen with WASAPI (fixed block size); never allocate here
        }
        engine.processBlock(mic, l, r, n, t);
        for (int c = 2; c < numOut; ++c)
            if (out[c] != nullptr) juce::FloatVectorOperations::clear(out[c], n);
    }

    void audioDeviceStopped() override { mainRate.store(0.0); }

    static int targetFor(int mainBs, int monBs) { return 2 * juce::jmax(mainBs, monBs, 64) + 256; }

    SingEngine& engine;
    std::vector<float> scratchL, scratchR;
    std::atomic<double> mainRate { 0.0 };
    std::atomic<int> mainBlock { 0 };
    std::atomic<double> slaveRate[kRouteBuses] {};
    std::atomic<int> slaveBlock[kRouteBuses] {};

    std::atomic<juce::int64> callbacks { 0 };
    std::atomic<float> maxCallbackMs { 0.0f }, maxIntervalMs { 0.0f };
    std::atomic<int> lateCallbacks { 0 };
    double lastStart = 0.0, periodMs = 10.0;  // audio-thread state
};

// an A bus output (headphones, speakers): pulls its mix from the bus's DriftBridge
struct AudioIO::SlaveCallback : public juce::AudioIODeviceCallback {
    SlaveCallback(SingEngine& e, MainCallback& m, int b) : engine(e), main(m), bus(b) {}

    void audioDeviceAboutToStart(juce::AudioIODevice* d) override
    {
        const double sr = d->getCurrentSampleRate();
        const int bs = d->getCurrentBufferSizeSamples();
        main.slaveRate[bus].store(sr);
        main.slaveBlock[bus].store(bs);
        const double mainSr = main.mainRate.load() > 0 ? main.mainRate.load() : sr;
        engine.busBridge(bus).configure(mainSr, sr, MainCallback::targetFor(main.mainBlock.load(), bs));
        engine.busBridge(bus).clearStats();
        scratch.assign((size_t) juce::jmax(bs, 4096), 0.0f);
        engine.setBusActive(bus, true);
    }

    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* out, int numOut, int n,
                                          const juce::AudioIODeviceCallbackContext&) override
    {
        if (numOut <= 0 || out == nullptr || out[0] == nullptr) return;
        float* r = numOut > 1 && out[1] != nullptr ? out[1] : (n <= (int) scratch.size() ? scratch.data() : nullptr);
        if (r == nullptr) { juce::FloatVectorOperations::clear(out[0], n); return; }
        // the same clock as the engine's push time (nowSec): the bridge corrects its fill with it
        engine.busBridge(bus).pull(out[0], r, n, nowSec());
        if (numOut == 1) juce::FloatVectorOperations::add(out[0], r, n), juce::FloatVectorOperations::multiply(out[0], 0.5f, n);
        for (int c = 2; c < numOut; ++c)
            if (out[c] != nullptr) juce::FloatVectorOperations::clear(out[c], n);
    }

    void audioDeviceStopped() override
    {
        engine.setBusActive(bus, false);
        main.slaveRate[bus].store(0.0);
    }

    SingEngine& engine;
    MainCallback& main;
    const int bus;
    std::vector<float> scratch;
};

struct AudioIO::CaptureCallback : public juce::AudioIODeviceCallback {
    explicit CaptureCallback(SingEngine& e) : engine(e) {}
    void audioDeviceAboutToStart(juce::AudioIODevice* d) override { rate = d->getCurrentSampleRate(); }
    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n,
                                          const juce::AudioIODeviceCallbackContext&) override
    {
        const double t = nowSec();
        if (numIn > 0 && in != nullptr) engine.probe().capture(in[0], n, rate, t);
        for (int c = 0; c < numOut; ++c)
            if (out[c] != nullptr) juce::FloatVectorOperations::clear(out[c], n);
    }
    void audioDeviceStopped() override {}
    SingEngine& engine;
    double rate = 48000.0;
};

// ------------------------------------------------------------------ setup
AudioIO::AudioIO(SingEngine& e) : engine(e)
{
    using juce::AudioIODeviceType;
    // shared mode only (see Settings.cpp: exclusive starved the callbacks and locks the microphone)
    for (auto mode : { juce::WASAPIDeviceMode::shared })
        if (auto* t = AudioIODeviceType::createAudioIODeviceType_WASAPI(mode)) {
            types.add(t);
            t->scanForDevices();
            t->addListener(this);
        }

    mainCb = std::make_unique<MainCallback>(engine);
    for (int k = 0; k < kRouteBuses; ++k)
        if (k != BusB1) slaveCb[(size_t) k] = std::make_unique<SlaveCallback>(engine, *mainCb, k);
    capCb = std::make_unique<CaptureCallback>(engine);
}

AudioIO::~AudioIO()
{
    stopTimer();
    close();
    for (auto* t : types) t->removeListener(this);
}

juce::AudioIODeviceType* AudioIO::typeObject(const juce::String& name) const
{
    const auto wanted = name.isNotEmpty() ? name : want.deviceType;
    for (auto* t : types)
        if (t->getTypeName() == wanted) return t;
    return types.getFirst();
}

juce::StringArray AudioIO::deviceTypes() const
{
    juce::StringArray s;
    for (auto* t : types) s.add(t->getTypeName());
    return s;
}

juce::StringArray AudioIO::inputNames(const juce::String& type) const
{
    auto* t = typeObject(type);
    return t != nullptr ? t->getDeviceNames(true) : juce::StringArray();
}

juce::StringArray AudioIO::outputNames(const juce::String& type) const
{
    auto* t = typeObject(type);
    return t != nullptr ? t->getDeviceNames(false) : juce::StringArray();
}

juce::Array<int> AudioIO::bufferSizes() const
{
    if (mainDev != nullptr) {
        auto a = mainDev->getAvailableBufferSizes();
        if (!a.isEmpty()) return a;
    }
    return { 64, 128, 256, 480, 512, 1024 };
}

bool AudioIO::isCableInput(const juce::String& n) { return n.containsIgnoreCase("CABLE Input"); }
bool AudioIO::isCableOutput(const juce::String& n) { return n.containsIgnoreCase("CABLE Output"); }

bool AudioIO::isLoopbackPair(const juce::String& send, const juce::String& capture)
{
    if (isCableInput(send) && isCableOutput(capture)) return true;
    // Steam's virtual microphone also loops back (measured 2026-12-03: works, but mono 44.1 kHz and
    // about one dropout per second, so it is only accepted for measuring, not offered as the cable)
    return send.containsIgnoreCase("Steam Streaming Microphone") && capture.containsIgnoreCase("Steam Streaming Microphone");
}

// Name pieces (case ignored) of devices that are not a microphone: loop-backs and software that
// sits between a microphone and other programs. General product / driver words only, never one
// PC's device names. Short words must stand alone ("NDI" not inside "Indicator").
static const struct { const char* part; bool wholeWord; const char* why; } kVirtualNames[] = {
    { "CABLE Input", false, "VB-Cable: our send output" },
    { "CABLE Output", false, "VB-Cable: hears our send (feedback loop)" },
    { "VB-Audio", false, "VB-Audio virtual drivers" },
    { "Voicemeeter", false, "virtual mixer outputs" },
    { "Steam Streaming", false, "Steam's virtual speaker / microphone" },
    { "Stereo Mix", false, "loop-back of the speakers" },
    { "\xec\x8a\xa4\xed\x85\x8c\xeb\xa0\x88\xec\x98\xa4 \xeb\xaf\xb9\xec\x8a\xa4", false, "Stereo Mix, Korean Windows" },
    { "Sonar", false, "SteelSeries Sonar: processed copy of a real mic" },
    { "Voicemod", false, "voice changer's virtual mic" },
    { "Virtual", false, "any driver that calls itself virtual" },
    { "NVIDIA Broadcast", false, "noise removal's virtual mic" },
    { "Krisp", false, "noise removal's virtual mic" },
    { "Wave Link", false, "Elgato's virtual mixer" },
    { "NDI", true, "network audio" },
    { "OBS", true, "OBS virtual devices" },
};

static bool containsWord(const juce::String& n, const juce::String& w)
{
    for (int at = n.indexOfIgnoreCase(w); at >= 0; at = n.indexOfIgnoreCase(at + 1, w)) {
        const auto before = at > 0 ? n[at - 1] : (juce::juce_wchar) ' ';
        const auto after = at + w.length() < n.length() ? n[at + w.length()] : (juce::juce_wchar) ' ';
        if (!juce::CharacterFunctions::isLetterOrDigit(before) && !juce::CharacterFunctions::isLetterOrDigit(after)) return true;
    }
    return false;
}

bool AudioIO::isVirtualDevice(const juce::String& n)
{
    for (const auto& v : kVirtualNames) {
        const auto part = juce::String::fromUTF8(v.part);
        if (v.wholeWord ? containsWord(n, part) : n.containsIgnoreCase(part)) return true;
    }
    return false;
}

juce::String AudioIO::chooseMicrophone(const juce::StringArray& inputs, const juce::String& systemDefault, const juce::String& sendName)
{
    auto usable = [&sendName](const juce::String& n) {
        return n.isNotEmpty() && !isVirtualDevice(n) && !(sendName.isNotEmpty() && isLoopbackPair(sendName, n));
    };
    if (inputs.contains(systemDefault) && usable(systemDefault)) return systemDefault;
    for (auto& n : inputs) if (usable(n)) return n;
    return {};
}

juce::String AudioIO::firstRunMicrophone(const juce::String& saved, const juce::StringArray& inputs, const juce::String& systemDefault,
                                         const juce::String& sendName)
{
    if (saved.isNotEmpty()) return saved;   // the user's choice is never changed
    const auto real = chooseMicrophone(inputs, systemDefault, sendName);
    if (real.isNotEmpty()) return real;
    // no real microphone: keep the Windows default (not an empty choice), but never the device
    // that hears our own send (that would loop the send back into the microphone)
    auto noLoop = [&sendName](const juce::String& n) { return n.isNotEmpty() && !(sendName.isNotEmpty() && isLoopbackPair(sendName, n)); };
    if (inputs.contains(systemDefault) && noLoop(systemDefault)) return systemDefault;
    for (auto& n : inputs) if (noLoop(n)) return n;
    return {};
}

juce::String AudioIO::chooseTestOutput(const juce::StringArray& outputs)
{
    for (auto& n : outputs) if (isCableInput(n)) return n;
    for (auto& n : outputs) if (n.containsIgnoreCase("Steam Streaming Microphone")) return n;
    return {};
}

juce::String AudioIO::findLoopCapture(const juce::StringArray& inputs, const juce::String& send)
{
    for (auto& n : inputs) if (isLoopbackPair(send, n)) return n;
    return {};
}

juce::String AudioIO::findCableInput() const
{
    for (auto& n : outputNames()) if (isCableInput(n)) return n;
    return {};
}

juce::String AudioIO::findCableOutput() const
{
    for (auto& n : inputNames()) if (isCableOutput(n)) return n;
    return {};
}

juce::String AudioIO::defaultInputName() const
{
    auto* t = typeObject();
    if (t == nullptr) return {};
    const auto names = t->getDeviceNames(true);
    const int i = t->getDefaultDeviceIndex(true);
    return juce::isPositiveAndBelow(i, names.size()) ? names[i] : names[0];
}

void AudioIO::rescan()
{
    for (auto* t : types) t->scanForDevices();
}

// ------------------------------------------------------------------ open / close
juce::String AudioIO::open(const AppSettings& s)
{
    close();
    want = s;
    wantOpen = true;
    mainError = openMain();
    for (int k = 0; k < kRouteBuses; ++k)
        if (k != BusB1) slaveError[(size_t) k] = openSlave(k);
    startTimer(2000);
    check();
    return mainError;
}

void AudioIO::close()
{
    wantOpen = false;
    stopTimer();
    stopLatencyCapture();
    for (int k = 0; k < kRouteBuses; ++k)
        if (k != BusB1) closeSlave(k);
    closeMain();
}

void AudioIO::closeMain()
{
    if (mainDev != nullptr) {
        mainDev->stop();
        mainDev->close();
        mainDev.reset();
    }
}

void AudioIO::closeSlave(int bus)
{
    auto& d = slaveDev[(size_t) bus];
    if (d != nullptr) {
        d->stop();
        d->close();
        d.reset();
    }
    slaveName[(size_t) bus] = {};
    engine.setBusActive(bus, false);
}

juce::String AudioIO::busBlockReason(const AppSettings& s, int bus)
{
    const auto name = route::busDevice(s, bus);
    if (name.isEmpty() || route::isSend(bus)) return {};
    if (const int owner = route::duplicateOf(s, bus); owner >= 0) return route::usedByText(owner);
    if (s.inputName.isNotEmpty() && isLoopbackPair(name, s.inputName)) return K("마이크가 이 장치 소리를 듣습니다");
    return {};
}

static double pickRate(juce::AudioIODevice& d, double wanted)
{
    const auto rates = d.getAvailableSampleRates();
    for (double r : rates) if (std::abs(r - wanted) < 1.0) return r;
    for (double r : rates) if (std::abs(r - 48000.0) < 1.0) return r;
    return rates.isEmpty() ? 0.0 : rates[0];
}

static int pickBuffer(juce::AudioIODevice& d, int wanted)
{
    const auto sizes = d.getAvailableBufferSizes();
    if (wanted <= 0 || sizes.isEmpty()) return d.getDefaultBufferSize();
    for (int s : sizes) if (s >= wanted) return s;
    return sizes.getLast();
}

juce::String AudioIO::openMain()
{
    closeMain();
    auto* t = typeObject();
    if (t == nullptr) return K("WASAPI 없음");

    const auto ins = t->getDeviceNames(true);
    const auto outs = t->getDeviceNames(false);
    const juce::String in = ins.contains(want.inputName) ? want.inputName : juce::String();
    const juce::String out = outs.contains(want.outputName) ? want.outputName : juce::String();
    if (in.isEmpty() && out.isEmpty()) return K("마이크와 보낼 곳이 없습니다");

    mainDev.reset(t->createDevice(out, in));
    if (mainDev == nullptr) return K("장치를 열 수 없습니다");

    juce::BigInteger inCh, outCh;
    if (in.isNotEmpty()) inCh.setBit(0);
    if (out.isNotEmpty()) outCh.setRange(0, juce::jmin(2, juce::jmax(1, mainDev->getOutputChannelNames().size())), true);

    const auto err = mainDev->open(inCh, outCh, pickRate(*mainDev, want.sampleRate), pickBuffer(*mainDev, want.bufferSize));
    if (err.isNotEmpty()) {
        mainDev.reset();
        return err;
    }
    mainDev->start(mainCb.get());
    if (in.isEmpty()) return K("마이크가 없습니다");
    if (out.isEmpty()) return K("보낼 곳이 없습니다");
    return {};
}

juce::String AudioIO::openSlave(int bus)
{
    closeSlave(bus);
    const auto wanted = route::busDevice(want, bus);
    if (wanted.isEmpty()) return {};
    const auto blocked = busBlockReason(want, bus);
    if (blocked.isNotEmpty()) return blocked;
    auto* t = typeObject();
    // the saved name, or the same device after Windows renumbered it ("2- ...")
    const auto name = t != nullptr ? route::matchDeviceName(wanted, t->getDeviceNames(false)) : juce::String();
    if (name.isEmpty()) return K("듣는 장치가 없습니다");
    // the name really opened may differ from the saved one ("2- ..."): compare with what B1 and the other
    // A bus open. A bus before this one (B1, A1, A2) keeps the device; one after it gives it up.
    if (name == want.outputName) return route::usedByText(BusB1);
    for (int k = 0; k < kRouteBuses; ++k) {
        if (k == bus || route::isSend(k)) continue;
        const auto& other = slaveDev[(size_t) k];
        const bool otherOpen = other != nullptr && slaveName[(size_t) k] == name;
        const bool otherWants = route::matchDeviceName(route::busDevice(want, k), t->getDeviceNames(false)) == name;
        if (!otherOpen && !otherWants) continue;
        if (route::busRank(k) < route::busRank(bus)) return route::usedByText(k);
        if (otherOpen) {
            closeSlave(k);
            slaveError[(size_t) k] = route::usedByText(bus);
        }
    }

    auto& dev = slaveDev[(size_t) bus];
    dev.reset(t->createDevice(name, {}));
    if (dev == nullptr) return K("듣는 장치를 열 수 없습니다");

    juce::BigInteger outCh;
    outCh.setRange(0, juce::jmin(2, juce::jmax(1, dev->getOutputChannelNames().size())), true);
    const double mainRate = mainDev != nullptr ? mainDev->getCurrentSampleRate() : want.sampleRate;
    const auto err = dev->open({}, outCh, pickRate(*dev, mainRate), pickBuffer(*dev, want.bufferSize));
    if (err.isNotEmpty()) {
        dev.reset();
        return err;
    }
    slaveName[(size_t) bus] = name;
    dev->start(slaveCb[(size_t) bus].get());
    return {};
}

juce::String AudioIO::startLatencyCapture(const juce::String& name)
{
    stopLatencyCapture();
    auto* t = typeObject();
    if (t == nullptr || !t->getDeviceNames(true).contains(name)) return K("측정 장치가 없습니다");
    captureDev.reset(t->createDevice({}, name));
    if (captureDev == nullptr) return K("측정 장치를 열 수 없습니다");
    juce::BigInteger inCh;
    inCh.setBit(0);
    const double rate = mainDev != nullptr ? mainDev->getCurrentSampleRate() : 48000.0;
    const auto err = captureDev->open(inCh, {}, pickRate(*captureDev, rate), pickBuffer(*captureDev, want.bufferSize));
    if (err.isNotEmpty()) {
        captureDev.reset();
        return err;
    }
    captureDev->start(capCb.get());
    return {};
}

void AudioIO::stopLatencyCapture()
{
    if (captureDev != nullptr) {
        captureDev->stop();
        captureDev->close();
        captureDev.reset();
    }
}

DeviceStatus AudioIO::status() const
{
    DeviceStatus s;
    if (mainDev != nullptr && mainDev->isPlaying()) {
        s.mainOpen = true;
        s.hasInput = mainDev->getActiveInputChannels().countNumberOfSetBits() > 0;
        s.hasOutput = mainDev->getActiveOutputChannels().countNumberOfSetBits() > 0;
        s.sampleRate = mainDev->getCurrentSampleRate();
        s.bufferSize = mainDev->getCurrentBufferSizeSamples();
        s.inputLatency = mainDev->getInputLatencyInSamples();
        s.outputLatency = mainDev->getOutputLatencyInSamples();
    }
    s.mainError = mainError;
    s.busOpen[BusB1] = s.hasOutput;
    s.busRate[BusB1] = s.sampleRate;
    s.busBuffer[BusB1] = s.bufferSize;
    s.busDeviceUsed[BusB1] = s.hasOutput ? want.outputName : juce::String();
    for (int k = 0; k < kRouteBuses; ++k) {
        if (k == BusB1) continue;
        const auto& d = slaveDev[(size_t) k];
        if (d != nullptr && d->isPlaying()) {
            s.busOpen[k] = true;
            s.busRate[k] = d->getCurrentSampleRate();
            s.busBuffer[k] = d->getCurrentBufferSizeSamples();
            s.busDeviceUsed[k] = slaveName[(size_t) k];
        }
        s.busError[k] = slaveError[(size_t) k];
    }
    s.monitorOpen = s.busOpen[BusA1];
    s.monitorRate = s.busRate[BusA1];
    s.monitorBuffer = s.busBuffer[BusA1];
    s.monitorError = s.busError[BusA1];
    return s;
}

CallbackStats AudioIO::callbackStats() const
{
    CallbackStats c;
    c.callbacks = mainCb->callbacks.load();
    c.maxCallbackMs = mainCb->maxCallbackMs.load();
    c.maxIntervalMs = mainCb->maxIntervalMs.load();
    c.lateCallbacks = mainCb->lateCallbacks.load();
    c.periodMs = mainCb->periodMs;
    if (mainDev != nullptr) {
        c.inputXruns = mainDev->getXRunCount();
        c.typeName = mainDev->getTypeName();
        c.bitDepth = mainDev->getCurrentBitDepth();
        c.inputChannels = mainDev->getActiveInputChannels().countNumberOfSetBits();
        c.outputChannels = mainDev->getActiveOutputChannels().countNumberOfSetBits();
    }
    return c;
}

// ------------------------------------------------------------------ recovery
void AudioIO::audioDeviceListChanged()
{
    check();
}

void AudioIO::timerCallback()
{
    check();
}

void AudioIO::check()
{
    if (wantOpen) {
        auto* t = typeObject();
        const auto ins = t != nullptr ? t->getDeviceNames(true) : juce::StringArray();
        const auto outs = t != nullptr ? t->getDeviceNames(false) : juce::StringArray();

        // main: (re)open when it stopped, or when a wanted device that was missing came back
        const bool inWantedAvail = want.inputName.isNotEmpty() && ins.contains(want.inputName);
        const bool outWantedAvail = want.outputName.isNotEmpty() && outs.contains(want.outputName);
        const bool mainAlive = mainDev != nullptr && mainDev->isPlaying();
        const bool mainLostDevice = mainAlive
            && ((want.inputName.isNotEmpty() && !ins.contains(want.inputName) && mainDev->getActiveInputChannels().countNumberOfSetBits() > 0)
                || (want.outputName.isNotEmpty() && !outs.contains(want.outputName) && mainDev->getActiveOutputChannels().countNumberOfSetBits() > 0));
        const bool mainMissingPart = mainAlive
            && ((inWantedAvail && mainDev->getActiveInputChannels().countNumberOfSetBits() == 0)
                || (outWantedAvail && mainDev->getActiveOutputChannels().countNumberOfSetBits() == 0));

        if (mainLostDevice) {
            closeMain();
            mainError = K("장치가 빠졌습니다");
        }
        if ((!mainAlive || mainLostDevice || mainMissingPart) && (inWantedAvail || outWantedAvail))
            mainError = openMain();
        else if (!mainAlive && !(inWantedAvail || outWantedAvail))
            mainError = K("마이크와 보낼 곳이 없습니다");

        // A buses, each on its own (one lost device never touches the others)
        for (int k = 0; k < kRouteBuses; ++k)
            if (k != BusB1) checkSlave(k, ins, outs);
    }

    const auto st = status();
    juce::String sig;
    sig << (int) st.mainOpen << (int) st.hasInput << (int) st.hasOutput << (int) st.monitorOpen << st.mainError << "|"
        << st.monitorError << "|" << st.sampleRate << "|" << st.bufferSize;
    for (int k = 0; k < kRouteBuses; ++k) sig << "|" << (int) st.busOpen[k] << st.busError[k];
    if (sig != lastSignature) {
        lastSignature = sig;
        if (onStatusChanged) onStatusChanged();
    }
}

void AudioIO::checkSlave(int bus, const juce::StringArray&, const juce::StringArray& outs)
{
    const auto wanted = route::busDevice(want, bus);
    if (wanted.isEmpty()) return;
    auto& err = slaveError[(size_t) bus];
    if (busBlockReason(want, bus).isNotEmpty()) return;   // stays closed, the reason is shown
    const auto& dev = slaveDev[(size_t) bus];
    const bool alive = dev != nullptr && dev->isPlaying();
    const auto avail = route::matchDeviceName(wanted, outs);
    if (alive && (avail.isEmpty() || avail != slaveName[(size_t) bus])) {
        closeSlave(bus);   // unplugged (or a different device took the name)
        err = K("듣는 장치가 빠졌습니다");
        if (avail.isNotEmpty()) err = openSlave(bus);
    } else if (!alive && avail.isNotEmpty()) {
        err = openSlave(bus);
    } else if (!alive) {
        err = K("듣는 장치가 없습니다");
    }
}

}  // namespace sm
