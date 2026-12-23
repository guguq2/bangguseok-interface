// SingModeTests - engine unit tests (no devices, no sound).
#include "core/Controller.h"
#include "core/DriftFifo.h"
#include "core/LatencyProbe.h"
#include "core/Settings.h"
#include "core/SingEngine.h"
#include "core/Songs.h"
#include "core/ToneTilt.h"
#include "core/VoicePresets.h"
#include "platform/Hotkeys.h"
#include "platform/Win32Util.h"
#include "ui/AppWindows.h"
#include "ui/Views.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <cstdio>
#include <random>

using namespace sm;

static int failures = 0;
static void report(const char* name, bool ok, const juce::String& detail)
{
    std::printf("[%s] %s  %s\n", ok ? "PASS" : "FAIL", name, detail.toRawUTF8());
    if (!ok) ++failures;
}

static constexpr double kPi = 3.14159265358979323846;

// ------------------------------------------------------------------ 1. mode crossfade has no click
static void testCrossfade()
{
    const double sr = 48000.0;
    const int block = 128;
    SingEngine e(false);
    AppSettings s;
    s.reverb = 1.0f;  // make the two paths as different as possible
    e.applySettings(s);
    e.prepare(sr, block);

    const int total = (int) (sr * 3.0);
    std::vector<float> in((size_t) total), outL((size_t) total), outR((size_t) total);
    for (int i = 0; i < total; ++i) in[(size_t) i] = 0.5f * (float) std::sin(2.0 * kPi * 220.0 * i / sr);

    const int switch1 = (int) sr, switch2 = (int) (2 * sr);
    for (int pos = 0; pos < total; pos += block) {
        if (pos == switch1) e.setMode(Mode::Sing);
        if (pos == switch2) e.setMode(Mode::Talk);
        e.processBlock(in.data() + pos, outL.data() + pos, outR.data() + pos, block, pos / sr);
    }
    auto maxDiff = [&](int a, int b) {
        float m = 0.0f;
        for (int i = juce::jmax(1, a); i < b; ++i) {
            m = juce::jmax(m, std::fabs(outL[(size_t) i] - outL[(size_t) i - 1]));
            m = juce::jmax(m, std::fabs(outR[(size_t) i] - outR[(size_t) i - 1]));
        }
        return m;
    };
    const int fade = (int) (0.040 * sr);
    const float steadyTalk = maxDiff((int) (0.5 * sr), switch1);
    const float steadySing = maxDiff(switch1 + fade + 2000, switch2);
    const float steady = juce::jmax(steadyTalk, steadySing);
    const float t1 = maxDiff(switch1 - 64, switch1 + fade + 64);
    const float t2 = maxDiff(switch2 - 64, switch2 + fade + 64);

    // the same switch done without a crossfade (hard cut) for comparison
    const float hardJump = std::fabs(outL[(size_t) switch1 + fade + 10] - in[(size_t) switch1 + fade + 10]);
    const bool ok = t1 <= steady * 1.10f + 1.0e-4f && t2 <= steady * 1.10f + 1.0e-4f;
    report("mode crossfade (max sample step)", ok,
           "steady=" + juce::String(steady, 5) + " toSing=" + juce::String(t1, 5) + " toTalk=" + juce::String(t2, 5)
               + " (talk/sing path gap at that point=" + juce::String(hardJump, 4) + ")");
}

// ------------------------------------------------------------------ 2. monitor FIFO across drifting clocks
static void testDrift(double drift, double prodRate, double consRate, int prodBlock, int consBlock)
{
    DriftFifo f;
    const int target = 2 * juce::jmax(prodBlock, consBlock) + 256;
    f.configure(prodRate, consRate, target);

    const double realProd = prodRate * (1.0 + drift);  // the producer's clock runs off by `drift`
    const double seconds = 30.0;
    double tProd = 0.0, tCons = 0.0;
    int64_t prodIndex = 0, consIndex = 0;
    int64_t prodSamples = 0;
    std::vector<float> pl((size_t) prodBlock), cl((size_t) consBlock), cr((size_t) consBlock);
    float maxStep = 0.0f, prev = 0.0f;
    bool started = false;
    float fillMin = 1e9f, fillMax = -1e9f;
    int underAfterStart = 0, overAfterStart = 0;
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> jitter(-0.0004, 0.0004);  // +-0.4 ms scheduling jitter

    while (tCons < seconds) {
        if (tProd <= tCons) {
            for (int i = 0; i < prodBlock; ++i)
                pl[(size_t) i] = 0.5f * (float) std::sin(2.0 * kPi * 440.0 * (double) (prodSamples + i) / prodRate);
            f.push(pl.data(), pl.data(), prodBlock);
            prodSamples += prodBlock;
            ++prodIndex;
            tProd = prodIndex * prodBlock / realProd + jitter(rng);
        } else {
            f.pull(cl.data(), cr.data(), consBlock);
            for (int i = 0; i < consBlock; ++i) {
                if (started) maxStep = juce::jmax(maxStep, std::fabs(cl[(size_t) i] - prev));
                prev = cl[(size_t) i];
            }
            if (!started && tCons > 1.0) {
                started = true;
                underAfterStart = f.underflowCount();
                overAfterStart = f.overflowCount();
            }
            if (started) {
                fillMin = juce::jmin(fillMin, f.fillFrames());
                fillMax = juce::jmax(fillMax, f.fillFrames());
            }
            ++consIndex;
            tCons = consIndex * consBlock / consRate + jitter(rng);
        }
    }
    const int under = f.underflowCount() - underAfterStart;
    const int over = f.overflowCount() - overAfterStart;
    const float expectedStep = (float) (2.0 * kPi * 440.0 / consRate * 0.5) * 1.15f;
    const bool ok = under == 0 && over == 0 && f.underflowCount() == 0 && f.overflowCount() == 0 && maxStep < expectedStep
        && fillMax < (float) target * 1.6f;
    juce::String name = "monitor fifo drift ";
    name << (drift >= 0 ? "+" : "") << juce::String(drift * 100.0, 2) << "% " << (int) prodRate << "->" << (int) consRate
         << " blocks " << prodBlock << "/" << consBlock;
    report(name.toRawUTF8(), ok,
           "30s under=" + juce::String(f.underflowCount()) + " over=" + juce::String(f.overflowCount()) + " fill="
               + juce::String(fillMin, 0) + ".." + juce::String(fillMax, 0) + " target=" + juce::String(target)
               + " ratioAdj=" + juce::String(f.ratioAdjust() * 100.0f, 4) + "% maxStep=" + juce::String(maxStep, 4)
               + " (sine limit " + juce::String(expectedStep, 4) + ")");
}

// ------------------------------------------------------------------ 3. MR mix level
static juce::File writeSineWav(const juce::File& f, double sr, double hz, float amp, double seconds)
{
    juce::AudioBuffer<float> b(2, (int) (sr * seconds));
    for (int i = 0; i < b.getNumSamples(); ++i) {
        const float v = amp * (float) std::sin(2.0 * kPi * hz * i / sr);
        b.setSample(0, i, v);
        b.setSample(1, i, v);
    }
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
    auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}.withSampleRate(sr).withNumChannels(2).withBitsPerSample(24));
    if (w) w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
    return f;
}

static void testMrLevel(double fileRate)
{
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("singmode_test_mr_" + juce::String((int) fileRate) + ".wav");
    writeSineWav(file, fileRate, 1000.0, 0.5f, 3.0);

    const double sr = 48000.0;
    const int block = 256;
    SingEngine e(false);
    AppSettings s;
    s.mrVolume = 0.5f;
    e.applySettings(s);
    e.prepare(sr, block);
    e.setMode(Mode::Sing);
    auto& mr = e.mr();
    mr.load(file);
    mr.service();
    mr.play();

    const int total = (int) (sr * 2.0);
    std::vector<float> l((size_t) total), r((size_t) total);
    for (int pos = 0; pos < total; pos += block) {
        mr.service();
        e.processBlock(nullptr, l.data() + pos, r.data() + pos, block, pos / sr);
    }
    double sum = 0.0;
    const int from = (int) (0.2 * sr);
    for (int i = from; i < total; ++i) sum += (double) l[(size_t) i] * l[(size_t) i];
    const double rms = std::sqrt(sum / (total - from));
    const double expected = 0.5 * 0.5 / std::sqrt(2.0);
    const double errDb = 20.0 * std::log10(rms / expected);
    const bool ok = std::abs(errDb) < 0.2 && mr.underruns() == 0;
    report(("MR mix level (file " + juce::String((int) fileRate) + " Hz, vol 50%)").toRawUTF8(), ok,
           "rms=" + juce::String(rms, 5) + " expected=" + juce::String(expected, 5) + " err=" + juce::String(errDb, 3)
               + " dB underruns=" + juce::String(mr.underruns()) + " pos=" + juce::String(mr.positionSeconds(), 3) + "s");

    // switching to talk mode stops the MR with a fade
    e.setMode(Mode::Talk);
    for (int pos = 0; pos < (int) (0.1 * sr); pos += block) {
        mr.service();
        e.processBlock(nullptr, l.data(), r.data(), block, 0.0);
    }
    float tail = 0.0f;
    for (int i = 0; i < block; ++i) tail = juce::jmax(tail, std::fabs(l[(size_t) i]));
    report("talk mode stops MR", !mr.isPlaying() && tail < 1.0e-6f,
           "playing=" + juce::String((int) mr.isPlaying()) + " peakAfter100ms=" + juce::String(tail, 6));
    file.deleteFile();
}

// ------------------------------------------------------------------ 4. settings round trip
static void testSettings()
{
    AppSettings a;
    a.deviceType = "Windows Audio";  // shared mode only (exclusive is normalised below)
    a.inputName = juce::String::fromUTF8("USB 마이크");
    a.outputName = "CABLE Input (VB-Audio Virtual Cable)";
    a.monitorName = juce::String::fromUTF8("헤드폰");
    a.captureName = "CABLE Output (VB-Audio Virtual Cable)";
    a.bufferSize = 0;
    a.sampleRate = 44100.0;
    a.singKey = { 0x77, 2 };
    a.talkKey = { 0x76, 4 };
    a.tune.key = 9;
    a.tune.scale = singdsp::Scale::Minor;
    singdsp::applyScale(a.tune);
    a.tune.noteEnabled[1] = true;
    a.tune.retuneSpeed = 37.0f;
    a.tune.humanize = 12.5f;
    a.tune.flexTune = 40.0f;
    a.tune.naturalVibrato = -3.5f;
    a.tune.transpose = -2;
    a.tune.detuneHz = 442.0f;
    a.tune.voice = singdsp::VoiceType::LowMale;
    a.tune.tracking = 71.0f;
    a.reverb = 0.42f;
    a.gateThresholdDb = -52.0f;
    a.mrVolume = 0.33f;
    a.monitorVoiceOn = false;
    a.monitorVoiceVolume = 0.25f;
    a.monitorMrOn = true;
    a.monitorMrVolume = 0.9f;
    a.lastMrFile = juce::String::fromUTF8("C:\\Example\\노래\\곡 A.mp3");
    a.firstRunDone = true;
    a.measuredLoopMs = 23.5;

    const auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_test_settings.json");
    const bool saved = a.saveTo(f);
    bool loadedOk = false;
    const auto b = AppSettings::loadFrom(f, &loadedOk);
    report("settings save/load round trip", saved && loadedOk && a == b,
           "saved=" + juce::String((int) saved) + " loaded=" + juce::String((int) loadedOk) + " equal=" + juce::String((int) (a == b))
               + " bytes=" + juce::String(f.getSize()));

    {   // an older file with exclusive mode and a chosen buffer opens in shared mode, device buffer
        auto v = a.toVar();
        v["devices"].getDynamicObject()->setProperty("type", "Windows Audio (Exclusive Mode)");
        v["devices"].getDynamicObject()->setProperty("bufferSize", 144);
        const auto e = AppSettings::fromVar(v);
        report("settings: exclusive mode / buffer read back as shared / device default",
               e.deviceType == "Windows Audio" && e.bufferSize == 0, "type=" + e.deviceType + " buffer=" + juce::String(e.bufferSize));
    }
    {
        const AppSettings d;
        const double db = 20.0 * std::log10(d.monitorVoiceVolume);
        report("monitor volume defaults about -12 dB", std::abs(db + 12.0) < 0.5 && d.monitorMrVolume == d.monitorVoiceVolume,
               "voice=" + juce::String(db, 2) + " dB mr=" + juce::String(20.0 * std::log10(d.monitorMrVolume), 2) + " dB");
    }

    f.replaceWithText("{ not json");
    bool ok2 = true;
    const auto c = AppSettings::loadFrom(f, &ok2);
    report("settings: broken file -> defaults", !ok2 && c == AppSettings(), "");
    f.deleteFile();
}

// ------------------------------------------------------------------ 5. no NaN out
static void testNoNaN()
{
    const double sr = 48000.0;
    const int block = 192;
    SingEngine e(false);
    AppSettings s;
    s.reverb = 1.0f;
    e.applySettings(s);
    e.prepare(sr, block);
    e.setMonitorActive(true);
    e.monitorFifo().configure(sr, sr, 1024);

    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::vector<float> in((size_t) block), l((size_t) block), r((size_t) block), ml((size_t) block), mr((size_t) block);
    int bad = 0;
    for (int b = 0; b < 2000; ++b) {
        for (auto& x : in) x = u(rng) * (b % 50 == 0 ? 1000.0f : 1.0f);
        if (b == 500) in[3] = std::numeric_limits<float>::quiet_NaN();
        if (b == 501) in[5] = std::numeric_limits<float>::infinity();
        if (b % 300 == 0) e.setMode(e.mode() == Mode::Sing ? Mode::Talk : Mode::Sing);
        e.processBlock(in.data(), l.data(), r.data(), block, b * block / sr);
        e.monitorFifo().pull(ml.data(), mr.data(), block);
        for (int i = 0; i < block; ++i)
            if (!std::isfinite(l[(size_t) i]) || !std::isfinite(r[(size_t) i]) || !std::isfinite(ml[(size_t) i]) || !std::isfinite(mr[(size_t) i]))
                ++bad;
    }
    report("no NaN/Inf in send or monitor output", bad == 0,
           "badSamples=" + juce::String(bad) + " sanitizedInputs=" + juce::String(e.nonFiniteCount()));
}

// ------------------------------------------------------------------ 5b. monitor fades in (simulated device)
// The monitor output was never tried with real sound: it must start silent and rise over 0.5 s.
static void testMonitorFadeIn()
{
    const double sr = 48000.0;
    const int block = 480;
    SingEngine e(false);
    AppSettings s;  // defaults: talk mode, monitor voice on at the default volume
    e.applySettings(s);
    e.prepare(sr, block);
    e.monitorFifo().configure(sr, sr, 1024);

    std::vector<float> in((size_t) block), l((size_t) block), r((size_t) block), ml((size_t) block), mr((size_t) block);
    std::vector<float> mon;
    juce::int64 n = 0;
    auto run = [&](int blocks) {
        for (int b = 0; b < blocks; ++b) {
            for (int i = 0; i < block; ++i) in[(size_t) i] = 0.5f * (float) std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * (double) (n + i) / sr);
            n += block;
            e.processBlock(in.data(), l.data(), r.data(), block, (double) n / sr);
            e.monitorFifo().pull(ml.data(), mr.data(), block);  // the "second device" callback
            mon.insert(mon.end(), ml.begin(), ml.end());
        }
    };
    run(50);                 // monitor device not started yet: nothing is pushed
    mon.clear();
    e.setMonitorActive(true);  // what MonitorCallback::audioDeviceAboutToStart does
    run(150);                // 1.5 s

    size_t start = 0;
    while (start < mon.size() && std::fabs(mon[start]) < 1.0e-6f) ++start;
    auto peakAt = [&](double t0, double len) {
        float p = 0.0f;
        for (size_t i = start + (size_t) (t0 * sr); i < std::min(mon.size(), start + (size_t) ((t0 + len) * sr)); ++i) p = std::max(p, std::fabs(mon[i]));
        return p;
    };
    const float first = peakAt(0.0, 0.010), mid = peakAt(0.245, 0.010), steady = peakAt(0.7, 0.2);
    const float expected = 0.5f * s.monitorVoiceVolume;
    const bool ok = start < mon.size() && first < 0.05f * steady /* the FIFO starts a few ms into the ramp */ && mid > 0.4f * steady && mid < 0.6f * steady
                    && std::abs(20.0f * std::log10(steady / expected)) < 0.5f;
    report("monitor output fades in from 0 over 0.5 s at about -12 dB", ok,
           "first10ms=" + juce::String(first, 5) + " at0.25s=" + juce::String(mid, 4) + " steady=" + juce::String(steady, 4)
               + " expected=" + juce::String(expected, 4));
}

// ------------------------------------------------------------------ 6. latency probe (simulated loop)
static void testLatencyProbe()
{
    LatencyProbe p;
    const double sr = 48000.0;
    const int emitBlock = 128, capBlock = 480, delay = 1234;  // 25.71 ms
    std::vector<float> line((size_t) (sr * 6), 0.0f);
    p.start(5, 0.2);
    std::vector<float> l((size_t) emitBlock), r((size_t) emitBlock);
    int capPos = 0;
    for (int pos = 0; pos + emitBlock < (int) line.size() - delay; pos += emitBlock) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        p.emit(l.data(), r.data(), emitBlock, sr, pos / sr);
        for (int i = 0; i < emitBlock; ++i) line[(size_t) (pos + i + delay)] = l[(size_t) i];
        // the capture side gets whole blocks once they are complete
        while (capPos + capBlock <= pos + emitBlock) {
            p.capture(line.data() + capPos, capBlock, sr, (capPos + capBlock - 1) / sr);
            capPos += capBlock;
        }
        if (!p.isRunning()) break;
    }
    const double ms = p.medianMs();
    const double expected = 1000.0 * delay / sr;
    report("latency probe (simulated 25.7 ms loop)", p.resultCount() == 5 && std::abs(ms - expected) < 0.1,
           "clicks=" + juce::String(p.resultCount()) + " misses=" + juce::String(p.missCount()) + " median="
               + juce::String(ms, 3) + " ms expected=" + juce::String(expected, 3));
}

// ------------------------------------------------------------------ 7. scale helper
static void testScale()
{
    singdsp::TuneParams t;
    t.key = 2;  // D major: D E F# G A B C#
    t.scale = singdsp::Scale::Major;
    singdsp::applyScale(t);
    const std::array<bool, 12> want { false, true, true, false, true, false, true, true, false, true, false, true };
    report("applyScale D major", t.noteEnabled == want, juce::String("dsp=") + singdsp::version());
}

// ------------------------------------------------------------------ 8. song list round trip
static void testSongs()
{
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_test_songs");
    dir.createDirectory();
    const auto mr = writeSineWav(dir.getChildFile(juce::String::fromUTF8("곡 A_mr.wav")), 48000.0, 440.0, 0.1f, 0.2);
    const auto f = dir.getChildFile("songs.json");

    SongLibrary a;
    auto& s1 = a.add(mr);
    s1.harmonyFile = dir.getChildFile(juce::String::fromUTF8("없는 화음.wav")).getFullPathName();
    s1.key = 7;
    s1.scale = singdsp::Scale::Minor;
    auto& s2 = a.add(dir.getChildFile("gone.mp3"));
    s2.title = juce::String::fromUTF8("곡 B");
    const bool saved = a.save(f);
    SongLibrary b;
    bool broken = true;
    const bool loaded = b.load(f, &broken);
    const bool equal = a.songs.size() == b.songs.size() && a.songs[0] == b.songs[0] && a.songs[1] == b.songs[1];
    const bool flags = !b.songs[0].mrMissing() && b.songs[0].harmonyMissing() && b.songs[1].mrMissing() && !b.songs[1].hasHarmony();
    report("songs.json save/load round trip + missing files flagged", saved && loaded && !broken && equal && flags,
           "songs=" + juce::String((int) b.songs.size()) + " equal=" + juce::String((int) equal) + " flags=" + juce::String((int) flags));

    f.replaceWithText("[[[ broken");
    SongLibrary c;
    const bool ok = c.load(f, &broken);
    report("songs.json broken -> empty list, flagged", !ok && broken && c.songs.empty(), "");
    dir.deleteRecursively();
}

// ------------------------------------------------------------------ 9. MR + harmony track stay sample-locked
static juce::File writeWav(const juce::File& f, double sr, const std::vector<float>& mono)
{
    juce::AudioBuffer<float> b(2, (int) mono.size());
    for (int i = 0; i < b.getNumSamples(); ++i) {
        b.setSample(0, i, mono[(size_t) i]);
        b.setSample(1, i, mono[(size_t) i]);
    }
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
    auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}.withSampleRate(sr).withNumChannels(2).withBitsPerSample(32)
                                         .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
    if (w) w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
    return f;
}

static void readPlayer(MrPlayer& p, std::vector<float>& l, std::vector<float>& hl, int frames)
{
    l.assign((size_t) frames, 0.0f);
    hl.assign((size_t) frames, 0.0f);
    std::vector<float> r((size_t) frames), hr((size_t) frames);
    for (int pos = 0; pos < frames; pos += 256) {
        p.service();
        const int n = juce::jmin(256, frames - pos);
        p.read(l.data() + pos, r.data() + pos, n, hl.data() + pos, hr.data() + pos);
    }
}

static void testTrackSync()
{
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_test_sync");
    dir.createDirectory();
    const double sr = 48000.0;

    {   // same rate, different lengths: the harmony track must equal the MR sample for sample
        std::vector<float> ramp3((size_t) (3 * sr)), ramp2((size_t) (2 * sr));
        for (size_t i = 0; i < ramp3.size(); ++i) ramp3[i] = (float) ((int) (i % 997) - 498) / 600.0f;
        std::copy(ramp3.begin(), ramp3.begin() + (long) ramp2.size(), ramp2.begin());
        const auto mrF = writeWav(dir.getChildFile("mr.wav"), sr, ramp3), hF = writeWav(dir.getChildFile("h.wav"), sr, ramp2);
        MrPlayer p(false);
        p.setOutputRate(sr);
        p.load(mrF, hF);
        p.service();
        p.play();
        std::vector<float> l, hl;
        int maxErr = 0;
        double worst = 0.0;
        auto check = [&](int frames) {
            readPlayer(p, l, hl, frames);
            for (int i = 0; i < frames; ++i) {
                const double d = std::fabs((double) l[(size_t) i] - hl[(size_t) i]);
                if (d > 0.0) ++maxErr;
                worst = juce::jmax(worst, d);
            }
        };
        check((int) (0.6 * sr));
        p.seekSeconds(1.2345);  // jump: both tracks must restart at the same output sample
        check((int) (0.6 * sr));
        p.seekSeconds(0.3);
        check((int) (0.5 * sr));
        const bool lenOk = std::abs(p.lengthSeconds() - 3.0) < 1.0e-6 && p.hasHarmony();
        report("MR + harmony track sample-locked (same rate, seeks)", maxErr == 0 && lenOk && p.underruns() == 0,
               "mismatchedSamples=" + juce::String(maxErr) + " maxDiff=" + juce::String(worst, 9) + " length=" + juce::String(p.lengthSeconds(), 3)
                   + "s (longest track)");
    }
    {   // different rates: an impulse at 1.5 s in both files must come out on the same output sample
        auto impulseAt = [](double rate, double seconds, double at) {
            std::vector<float> v((size_t) (rate * seconds), 0.0f);
            v[(size_t) std::llround(at * rate)] = 0.9f;
            return v;
        };
        const auto mrF = writeWav(dir.getChildFile("mr441.wav"), 44100.0, impulseAt(44100.0, 3.0, 1.5));
        const auto hF = writeWav(dir.getChildFile("h48.wav"), 48000.0, impulseAt(48000.0, 2.5, 1.5));
        MrPlayer p(false);
        p.setOutputRate(sr);
        p.load(mrF, hF);
        p.service();
        p.play();
        p.seekSeconds(1.0);
        std::vector<float> l, hl;
        readPlayer(p, l, hl, (int) (1.0 * sr));
        auto peakIndex = [](const std::vector<float>& v) {
            size_t k = 0;
            for (size_t i = 1; i < v.size(); ++i) if (std::fabs(v[i]) > std::fabs(v[k])) k = i;
            return (int) k;
        };
        const int a = peakIndex(l), b = peakIndex(hl);
        // the test drives the decoder by hand, so the first 256-sample read after the seek finds only stale
        // chunks (silence) until the next service() refills: the absolute position may be one read late
        const int expected = (int) (0.5 * sr);
        report("MR 44.1k + harmony 48k after a seek: same output sample (+-2 = resampler filter)",
               std::abs(a - b) <= 2 && b - expected >= -2 && b - expected <= 258,
               "mrPeak=" + juce::String(a) + " harmonyPeak=" + juce::String(b) + " expected=" + juce::String(expected)
                   + " diff=" + juce::String(a - b) + " samples");
    }
    dir.deleteRecursively();
}

// ------------------------------------------------------------------ 10. other program's sound: beat alignment delay
static void testLoopDelay()
{
    const double sr = 48000.0;
    const int block = 480;
    SingEngine e(false);
    AppSettings s;
    s.reverb = 0.0f;
    s.loopVolume = 1.0f;
    e.applySettings(s);
    e.prepare(sr, block);
    e.setMode(Mode::Sing);
    e.setGateThreshold(-200.0f);   // keep the gate open for the tiny test signal

    // what the controller computes: microphone input latency + processing
    const double inputMs = 30.0;
    const double autoMs = inputMs + 1000.0 * e.latencySamples() / sr;
    const double offsetMs = 5.0;
    e.setLoopDelayMs(autoMs + offsetMs);
    e.setLoopActive(true);

    const int total = (int) (2.0 * sr);
    const int micAt = (int) (1.0 * sr) + 37;                         // the singer's click
    const int loopAt = micAt - (int) std::lround(inputMs * sr / 1000.0);  // the song's beat they sang along to
    std::vector<float> mic((size_t) total, 1.0e-6f), outL((size_t) total), outR((size_t) total);
    mic[(size_t) micAt] = 0.5f;
    std::vector<float> cap((size_t) block);
    for (int pos = 0; pos < total; pos += block) {
        e.processBlock(mic.data() + pos, outL.data() + pos, outR.data() + pos, block, pos / sr);
        // the capture packet for this period arrives at its end (as with WASAPI)
        for (int i = 0; i < block; ++i) cap[(size_t) i] = (pos + i == loopAt) ? 0.25f : 0.0f;
        e.loopFifo().push(cap.data(), cap.data(), block);
    }
    // the voice leaves the sing path latencySamples() after it came in (the real DSP reshapes a click, so its
    // position comes from the contract, not a search); the loop click is the 0.25 peak away from the voice
    const int voicePeak = micAt + e.latencySamples();
    int loopPeak = -1;
    float best = 0.0f;   // the loop click is smeared a little by the FIFO's interpolation: take its peak
    for (int i = 0; i < total; ++i) {
        if (std::abs(i - voicePeak) < 120) continue;
        if (std::fabs(outL[(size_t) i]) > best) { best = std::fabs(outL[(size_t) i]); loopPeak = i; }
    }
    if (best < 0.05f) loopPeak = -1;
    const int voiceOut = voicePeak - e.latencySamples();   // where the voice really started
    const double gotMs = 1000.0 * (loopPeak - loopAt) / sr;
    const double alignMs = 1000.0 * (loopPeak - (voiceOut + e.latencySamples())) / sr;  // voice vs beat on the send output
    const bool ok = loopPeak > 0 && std::abs(gotMs - (autoMs + offsetMs)) < 0.1 && std::abs(alignMs - offsetMs) < 0.1
                    && e.loopFifo().underflowCount() <= 1;
    report("loop-back beat alignment (input 30 ms + processing, offset +5 ms)", ok,
           "auto=" + juce::String(autoMs, 2) + " ms applied=" + juce::String(gotMs, 2) + " ms beat-vs-voice=" + juce::String(alignMs, 2)
               + " ms (want +" + juce::String(offsetMs, 1) + ") fifo=" + juce::String(e.loopFifoLatencyMs(), 2) + " ms underflows="
               + juce::String(e.loopFifo().underflowCount()));

    // wanted delay shorter than the FIFO's own hold (e.g. mic latency 0 + 20 ms, or a negative offset):
    // the engine cannot go below the FIFO, and loopAppliedDelayMs() must say so (the screen shows it)
    {
        e.setLoopDelayMs(10.0);
        std::vector<float> z((size_t) block, 0.0f);
        for (int b = 0; b < 20; ++b) {
            e.processBlock(z.data(), outL.data(), outR.data(), block, 0.0);
            e.loopFifo().push(z.data(), z.data(), block);
        }
        const double applied = e.loopAppliedDelayMs(), fifoMs = e.loopFifoLatencyMs();
        report("loop-back: wanted 10 ms < FIFO hold -> applied = FIFO hold, reported truthfully", std::abs(applied - fifoMs) < 0.05 && fifoMs < 30.0,
               "applied=" + juce::String(applied, 2) + " ms fifo=" + juce::String(fifoMs, 2) + " ms");
    }

    // talk mode: not sent unless "also in talk mode"
    auto sendLevel = [&](bool inTalk) {
        e.setLoopMix(1.0f, inTalk);
        e.setMode(Mode::Talk);
        std::vector<float> sine((size_t) block), silent((size_t) block, 0.0f);
        float peak = 0.0f;
        for (int b = 0; b < 100; ++b) {
            for (int i = 0; i < block; ++i) sine[(size_t) i] = 0.3f * (float) std::sin(2.0 * kPi * 500.0 * (b * block + i) / sr);
            e.processBlock(silent.data(), outL.data(), outR.data(), block, 0.0);
            e.loopFifo().push(sine.data(), sine.data(), block);
            if (b > 60) for (int i = 0; i < block; ++i) peak = juce::jmax(peak, std::fabs(outL[(size_t) i]));
        }
        return peak;
    };
    const float off = sendLevel(false), on = sendLevel(true);
    report("loop-back in talk mode: off by default, on when chosen", off < 1.0e-5f && std::abs(on - 0.3f) < 0.01f,
           "talkDefault=" + juce::String(off, 6) + " talkAllowed=" + juce::String(on, 4));
}

// ------------------------------------------------------------------ 11. harmony path: levels, sides, lead in the centre
struct FakeHarmony {
    float left = 0.5f, right = 0.25f;
    std::vector<float> dly;   // the real Harmonizer has the corrector's latency: delay the fake by the same amount
    size_t pos = 0;
    static void run(void* ctx, const float* in, float* l, float* r, int n)
    {
        auto* self = (FakeHarmony*) ctx;
        for (int i = 0; i < n; ++i) {
            float x = in[i];
            if (!self->dly.empty()) { std::swap(x, self->dly[self->pos]); self->pos = (self->pos + 1) % self->dly.size(); }
            l[i] = x * self->left;
            r[i] = x * self->right;
        }
    }
};

static void testHarmonyMix()
{
    const double sr = 48000.0;
    const int block = 256;
    double hDiff = 0.0, hLead = 0.0, hAlign = 0.0;   // set by the fake-harmony run
    auto run = [&](FakeHarmony* fake, float reverb, double& rmsL, double& rmsR, double& maxLR) {
        SingEngine e(false);
        AppSettings s;
        s.reverb = reverb;
        e.applySettings(s);
        e.setGateThreshold(-200.0f);
        e.prepare(sr, block);
        if (fake) { fake->dly.assign((size_t) e.latencySamples(), 0.0f); fake->pos = 0; e.setHarmonyHookForTest(&FakeHarmony::run, fake); }
        e.setMode(Mode::Sing);
        const int total = (int) (1.5 * sr);
        std::vector<float> in((size_t) total), l((size_t) total), r((size_t) total);
        // a sine for the dry checks; noise with reverb (a pure tone hits each side's comb tunings differently)
        juce::Random rnd(7);
        for (int i = 0; i < total; ++i)
            in[(size_t) i] = reverb > 0.0f ? 0.2f * (rnd.nextFloat() * 2.0f - 1.0f) : 0.2f * (float) std::sin(2.0 * kPi * 329.6276 * i / sr);  // E4 is in C major: the corrector keeps it
        for (int pos = 0; pos < total; pos += block)
            e.processBlock(in.data() + pos, l.data() + pos, r.data() + pos, juce::jmin(block, total - pos), 0.0);
        double sl = 0, sr2 = 0, si = 0;
        maxLR = 0.0;
        const int from = (int) (0.5 * sr);
        for (int i = from; i < total; ++i) {
            sl += (double) l[(size_t) i] * l[(size_t) i];
            sr2 += (double) r[(size_t) i] * r[(size_t) i];
            si += (double) in[(size_t) i] * in[(size_t) i];
            maxLR = juce::jmax(maxLR, (double) std::fabs(l[(size_t) i] - r[(size_t) i]));
        }
        if (fake) {   // L - R = (0.5 - 0.25) * harmony, 2R - L = lead: independent of the lead's phase (PSOLA)
            const int lat = e.latencySamples();
            double sd = 0, sld = 0;
            hAlign = 0.0;
            for (int i = from; i < total; ++i) {
                const double dlr = (double) l[(size_t) i] - r[(size_t) i];
                const double ld = 2.0 * r[(size_t) i] - l[(size_t) i];
                sd += dlr * dlr;
                sld += ld * ld;
                hAlign = juce::jmax(hAlign, std::fabs(dlr - 0.25 * in[(size_t) (i - lat)]));
            }
            hDiff = std::sqrt(sd / si);
            hLead = std::sqrt(sld / si);
        }
        rmsL = std::sqrt(sl / si);   // relative to the input
        rmsR = std::sqrt(sr2 / si);
    };
    double l, r, d;
    FakeHarmony fake;
    run(&fake, 0.0f, l, r, d);
    const bool levels = std::abs(hDiff - 0.25) < 0.005 && std::abs(hLead - 1.0) < 0.02 && hAlign < 1.0e-4;
    report("harmony path: lead + harmony per side (fake harmony L 0.5 / R 0.25)", levels,
           "L-R=" + juce::String(hDiff, 4) + " (want 0.25) lead=2R-L=" + juce::String(hLead, 4)
               + " (want 1.0) harmony vs input delayed by latency maxErr=" + juce::String(hAlign, 7));

    run(nullptr, 0.0f, l, r, d);  // the stub Harmonizer is silent: lead only
    const bool centre = d < 1.0e-7 && std::abs(l - 1.0) < 0.01;
    double l3, r3, d3;
    run(nullptr, 0.3f, l3, r3, d3);
    const double sideDb = 20.0 * std::log10(l3 / r3);
    report("stereo output: lead in the centre (L == R dry, reverb 30% within 0.5 dB), sing level = talk level", centre && std::abs(sideDb) < 0.5,
           "dryMaxL-R=" + juce::String(d, 9) + " dryLevel=" + juce::String(l, 4) + " reverbL/R=" + juce::String(sideDb, 3) + " dB");
}

// ------------------------------------------------------------------ 12. harmony follows the transposed lead
// strongest frequency in [lo, hi] (Goertzel scan, 0.05 Hz steps)
static double peakHz(const float* x, int n, double sr, double lo, double hi)
{
    double best = lo, bestP = -1.0;
    for (double f = lo; f <= hi; f += 0.05) {
        const double c = 2.0 * std::cos(2.0 * kPi * f / sr);
        double s1 = 0, s2 = 0;
        for (int i = 0; i < n; ++i) { const double s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
        const double p = s1 * s1 + s2 * s2 - c * s1 * s2;
        if (p > bestP) { bestP = p; best = f; }
    }
    return best;
}

static void testHarmonyTranspose()
{
    if (juce::String(SINGMODE_DSP_KIND) != "real") {
        report("harmony follows transpose (C major, E4, 3rd above, +2 -> A4)", true, "skipped: stub harmonizer is silent");
        return;
    }
    const double sr = 48000.0;
    const int block = 256;
    SingEngine e(false);
    AppSettings s;
    s.reverb = 0.0f;
    s.tune.key = 0;
    s.tune.scale = singdsp::Scale::Major;
    singdsp::applyScale(s.tune);
    s.tune.transpose = 2;
    s.harmony = true;
    s.harmonyVoices[0] = { true, 2, -6.0f, -1.0f };   // a third above, hard left: L - R = harmony
    s.harmonyVoices[1].enabled = false;
    e.applySettings(s);
    e.setGateThreshold(-200.0f);
    e.prepare(sr, block);
    e.setMode(Mode::Sing);
    const int total = (int) (2.5 * sr);
    std::vector<float> in((size_t) total), l((size_t) total), r((size_t) total);
    for (int i = 0; i < total; ++i) in[(size_t) i] = 0.2f * (float) std::sin(2.0 * kPi * 329.6276 * i / sr);   // E4
    for (int pos = 0; pos < total; pos += block)
        e.processBlock(in.data() + pos, l.data() + pos, r.data() + pos, juce::jmin(block, total - pos), 0.0);
    const int from = (int) (1.0 * sr), n = total - from;
    std::vector<float> harm((size_t) n);
    for (int i = 0; i < n; ++i) harm[(size_t) i] = l[(size_t) (from + i)] - r[(size_t) (from + i)];
    const double hz = peakHz(harm.data(), n, sr, 400.0, 480.0);
    const double lead = peakHz(r.data() + from, n, sr, 340.0, 400.0);
    const double cH = 1200.0 * std::log2(hz / 440.0), cL = 1200.0 * std::log2(lead / 369.9944);
    report("harmony follows transpose (C major, E4, 3rd above, +2 -> A4)", std::abs(cH) < 16.0 && std::abs(cL) < 10.0,
           "harmony=" + juce::String(hz, 2) + " Hz (" + juce::String(cH, 1) + " cents from A4, detune +-6 allowed) lead=" + juce::String(lead, 2)
               + " Hz (" + juce::String(cL, 1) + " cents from F#4)");
}

// ------------------------------------------------------------------ recording
struct WavData {
    bool ok = false;
    int channels = 0, bits = 0;
    double rate = 0.0;
    juce::int64 length = -1;
    juce::AudioBuffer<float> buf;
};

static WavData readWavFile(const juce::File& f)
{
    WavData w;
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(f));
    if (r == nullptr) return w;
    w.ok = true;
    w.channels = (int) r->numChannels;
    w.bits = (int) r->bitsPerSample;
    w.rate = r->sampleRate;
    w.length = r->lengthInSamples;
    w.buf.setSize(w.channels, (int) w.length);
    r->read(&w.buf, 0, (int) w.length, 0, true, true);
    return w;
}

static juce::File freshTestDir(const juce::String& name)
{
    auto d = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_rec_test").getChildFile(name);
    d.deleteRecursively();   // our own temp test folder only
    d.createDirectory();
    return d;
}

static juce::File onlySubfolder(const juce::File& base)
{
    const auto subs = base.findChildFiles(juce::File::findDirectories, false);
    return subs.size() == 1 ? subs[0] : juce::File();
}

// engine with bypassed correction, reverb 0, no harmony; MR sine; noise "voice"
struct RecRig {
    SingEngine e { false };
    juce::File mrFile;
    std::mt19937 rng { 7 };
    std::uniform_real_distribution<float> uni { -0.1f, 0.1f };
    std::vector<float> in, l, r;
    int block = 256;
    double sr = 48000.0;
    juce::int64 processed = 0;
    bool sine = false;   // a steady 0.2 sine instead of noise (click checks)
    juce::int64 t = 0;

    RecRig()
    {
        mrFile = writeSineWav(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_rec_mr.wav"), sr, 220.0, 0.3f, 6.0);
        AppSettings s;
        s.reverb = 0.0f;
        s.harmony = false;
        s.tune.bypass = true;
        s.mrVolume = 0.5f;
        e.applySettings(s);
        e.setGateThreshold(-200.0f);
        e.prepare(sr, block);
        e.setMode(Mode::Sing);
        e.mr().load(mrFile);
        e.mr().service();
        e.mr().play();
        in.resize((size_t) block);
        l.resize((size_t) block);
        r.resize((size_t) block);
    }
    void run(double seconds)
    {
        const int blocks = (int) (seconds * sr / block);
        for (int b = 0; b < blocks; ++b) {
            for (auto& x : in) x = sine ? 0.2f * (float) std::sin(2.0 * kPi * 440.0 * (double) (t++) / sr) : uni(rng);
            e.mr().service();
            e.processBlock(in.data(), l.data(), r.data(), block, 0.0);
            processed += block;
        }
    }
};

static void testRecordFiles()
{
    const char* name = "recording: 4 files, same length, mix = voice + backing, raw lines up, mode switch";
    const auto base = freshTestDir("main");
    RecRig rig;
    Recorder rec(rig.e.recordTap());
    const auto err = rec.start(base, K("노래 1"), true, rig.sr);
    rig.processed = 0;
    rig.run(1.0);                     // sing
    rig.e.setMode(Mode::Talk);        // switch while recording: the files go on
    rig.run(1.0);
    rec.stop();                       // the engine is not called any more: a stopped device (waits 300 ms at most)
    const auto dir = onlySubfolder(base);
    const auto mix = readWavFile(dir.getChildFile(K("믹스.wav")));
    const auto voice = readWavFile(dir.getChildFile(K("목소리.wav")));
    const auto raw = readWavFile(dir.getChildFile(K("생목소리.wav")));
    const auto back = readWavFile(dir.getChildFile(K("반주.wav")));
    const bool headers = mix.ok && voice.ok && raw.ok && back.ok && mix.channels == 2 && voice.channels == 2 && raw.channels == 1
                         && back.channels == 2 && mix.bits == 24 && voice.bits == 32 && raw.bits == 32 && back.bits == 32 && std::abs(mix.rate - 48000.0) < 0.5;
    const bool sameLen = headers && mix.length == rig.processed && voice.length == mix.length && raw.length == mix.length
                         && back.length == mix.length;

    double maxRes = 0.0, peakMix = 0.0;
    int bestLag = 9999;
    double talkRms = 0.0;
    if (sameLen) {
        const int n = (int) mix.length;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i) {
                const double m = mix.buf.getSample(c, i);
                maxRes = juce::jmax(maxRes, std::abs(m - (voice.buf.getSample(c, i) + back.buf.getSample(c, i))));
                peakMix = juce::jmax(peakMix, std::abs(m));
            }
        // raw vs processed voice (sing part, correction bypassed): best lag in samples
        const int from = (int) (0.3 * rig.sr), len = (int) (0.5 * rig.sr);
        double best = -1.0;
        for (int lag = -2000; lag <= 2000; ++lag) {
            double acc = 0.0;
            for (int i = 0; i < len; ++i) acc += (double) raw.buf.getSample(0, from + i) * voice.buf.getSample(0, from + i + lag);
            if (acc > best) { best = acc; bestLag = lag; }
        }
        double s2 = 0.0;
        const int t0 = n - (int) (0.5 * rig.sr);
        for (int i = t0; i < n; ++i) s2 += (double) voice.buf.getSample(0, i) * voice.buf.getSample(0, i);
        talkRms = std::sqrt(s2 / (n - t0));
    }
    // 24-bit files: each value is rounded to 1/8388608, three files -> up to ~2e-7
    const double resDb = 20.0 * std::log10(juce::jmax(1.0e-12, maxRes));
    const bool ok = err.isEmpty() && headers && sameLen && maxRes < 1.0e-5 && bestLag == 0 && rec.droppedFrames() == 0
                    && talkRms > 0.01 && rec.note().isEmpty();
    report(name, ok,
           "err='" + err + "' folder=" + dir.getFileName() + " frames=" + juce::String(rig.processed) + " lengths=" + juce::String(mix.length) + "/"
               + juce::String(voice.length) + "/" + juce::String(raw.length) + "/" + juce::String(back.length) + " bits mix/stems=" + juce::String(mix.bits) + "/" + juce::String(voice.bits)
               + " residual max=" + juce::String(resDb, 1) + " dBFS (mix peak " + juce::String(20.0 * std::log10(juce::jmax(1.0e-12, peakMix)), 1)
               + " dBFS) raw-vs-voice lag=" + juce::String(bestLag) + " samples dropped=" + juce::String(rec.droppedFrames())
               + " talk-part voice rms=" + juce::String(talkRms, 4));
}

// same soft clipper as the engine's send output
static float testSafetyClip(float x)
{
    const float a = std::fabs(x);
    if (!(a > 0.8f)) return x;
    const float y = 0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f);
    return x < 0.0f ? -y : y;
}

static void testRecordStemsOverZero()
{
    const auto base = freshTestDir("over0");
    RecRig rig;
    rig.sine = true;                  // 0.2 sine
    rig.e.setInputGainDb(12.0f);      // x4 -> 0.8
    rig.e.setVoiceVolumeDb(6.0f);     // x2 -> 1.6 peak voice, well over 0 dBFS
    Recorder rec(rig.e.recordTap());
    const auto err = rec.start(base, {}, true, rig.sr);
    rig.run(1.0);
    rec.stop();
    const auto dir = onlySubfolder(base);
    const auto mix = readWavFile(dir.getChildFile(K("믹스.wav")));
    const auto voice = readWavFile(dir.getChildFile(K("목소리.wav")));
    const auto back = readWavFile(dir.getChildFile(K("반주.wav")));
    double voicePeak = 0.0, mixPeak = 0.0, maxErr = 0.0;
    const bool ok0 = err.isEmpty() && mix.ok && voice.ok && back.ok && voice.bits == 32 && mix.bits == 24 && mix.length == voice.length;
    if (ok0)
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < (int) mix.length; ++i) {
                const float v = voice.buf.getSample(c, i), b = back.buf.getSample(c, i);
                voicePeak = juce::jmax(voicePeak, (double) std::fabs(v));
                mixPeak = juce::jmax(mixPeak, (double) std::fabs(mix.buf.getSample(c, i)));
                maxErr = juce::jmax(maxErr, (double) std::fabs(mix.buf.getSample(c, i) - testSafetyClip(v + b)));
            }
    // mix is 24-bit: rounding up to 1/8388608
    const bool ok = ok0 && voicePeak > 1.5 && mixPeak <= 1.0 && maxErr < 2.0e-7;
    report("recording: voice over 0 dBFS -> float stems keep it whole, mix = softclip(voice + backing)", ok,
           "err='" + err + "' voice stem peak=" + juce::String(20.0 * std::log10(juce::jmax(1.0e-12, voicePeak)), 2) + " dBFS mix peak="
               + juce::String(20.0 * std::log10(juce::jmax(1.0e-12, mixPeak)), 2) + " dBFS max |mix - softclip(v+b)|="
               + juce::String(20.0 * std::log10(juce::jmax(1.0e-12, maxErr)), 1) + " dBFS");
}
static void testRecordMixOnly()
{
    const auto base = freshTestDir("mixonly");
    RecRig rig;
    Recorder rec(rig.e.recordTap());
    const auto err = rec.start(base, {}, false, rig.sr);
    rig.run(0.5);
    rec.stop();
    const auto dir = onlySubfolder(base);
    const auto wavs = dir.findChildFiles(juce::File::findFiles, false, "*.wav");
    const auto mix = readWavFile(dir.getChildFile(K("믹스.wav")));
    report("recording: stems off -> only 믹스.wav", err.isEmpty() && wavs.size() == 1 && mix.ok && mix.length == rig.processed,
           "files=" + juce::String(wavs.size()) + " mix length=" + juce::String(mix.length) + " frames=" + juce::String(rig.processed)
               + " folder=" + dir.getFileName());
}

static void testRecordOverflow()
{
    const auto base = freshTestDir("overflow");
    RecRig rig;
    rig.e.recordTap().setCapacity(2048);     // tiny FIFO
    Recorder rec(rig.e.recordTap());
    rec.writerStallMs = 200;                 // a very slow disk
    const auto err = rec.start(base, {}, true, rig.sr);
    rig.processed = 0;
    rig.run(1.0);                            // pushed much faster than real time
    rec.writerStallMs = 0;
    rec.stop();
    const auto dir = onlySubfolder(base);
    const auto mix = readWavFile(dir.getChildFile(K("믹스.wav")));
    const auto raw = readWavFile(dir.getChildFile(K("생목소리.wav")));
    const auto expected = rig.processed - rec.droppedFrames();
    const bool ok = err.isEmpty() && rec.dropEvents() > 0 && rec.droppedFrames() > 0 && mix.length == expected && raw.length == expected
                    && rec.note().contains(K("끊김")) && rec.noteIsProblem();
    report("recording: FIFO overflow drops whole blocks, counts them, audio never waits", ok,
           "dropEvents=" + juce::String(rec.dropEvents()) + " droppedFrames=" + juce::String(rec.droppedFrames()) + " of " + juce::String(rig.processed)
               + " mix=" + juce::String(mix.length) + " raw=" + juce::String(raw.length) + " note='" + rec.note() + "'");
}

static void testRecordDiskAndFolder()
{
    // not enough space at the start
    {
        const auto base = freshTestDir("disk_start");
        RecRig rig;
        Recorder rec(rig.e.recordTap());
        rec.freeBytes = [](const juce::File&) { return (juce::int64) 100 * 1024 * 1024; };
        const auto err = rec.start(base, {}, true, rig.sr);
        report("recording: < 500 MB free -> not started, one line", err.isNotEmpty() && !rec.isRecording() && !rig.e.recordTap().armed()
                   && onlySubfolder(base) == juce::File(), "err='" + err + "'");
    }
    // space runs out while recording
    {
        const auto base = freshTestDir("disk_mid");
        RecRig rig;
        Recorder rec(rig.e.recordTap());
        std::atomic<bool> low { false };
        rec.freeBytes = [&low](const juce::File&) { return low.load() ? (juce::int64) 10 * 1024 * 1024 : (juce::int64) 50 * 1024 * 1024 * 1024; };
        const auto err = rec.start(base, {}, true, rig.sr);
        rig.run(0.3);
        low = true;
        bool stopped = false;
        for (int i = 0; i < 300 && !stopped; ++i) {   // up to ~3 s of real time
            rig.run(0.01);
            juce::Thread::sleep(10);
            stopped = rec.service();
        }
        const auto mix = readWavFile(onlySubfolder(base).getChildFile(K("믹스.wav")));
        report("recording: disk runs low -> stops, files closed, one line", err.isEmpty() && stopped && !rec.isRecording() && mix.ok
                   && mix.length > 0 && rec.note().contains(K("디스크")),
               "note='" + rec.note() + "' mix length=" + juce::String(mix.length));
    }
    // a folder that cannot be made (below a file)
    {
        const auto base = freshTestDir("nowrite");
        const auto blocker = base.getChildFile("not_a_folder");
        blocker.replaceWithText("x");
        RecRig rig;
        Recorder rec(rig.e.recordTap());
        const auto err = rec.start(blocker.getChildFile("sub"), {}, true, rig.sr);
        report("recording: folder cannot be written -> one line", err == K("녹음 폴더에 쓸 수 없습니다") && !rec.isRecording(), "err='" + err + "'");
    }
}

static void testRecordLimitsAndRestart()
{
    {   // length limit (shortened for the test): stops by itself, exactly at the limit
        const auto base = freshTestDir("limit");
        RecRig rig;
        Recorder rec(rig.e.recordTap());
        rec.maxFramesForTest = 24000;
        const auto err = rec.start(base, {}, true, rig.sr);
        bool stopped = false;
        for (int i = 0; i < 300 && !stopped; ++i) {
            rig.run(0.05);
            juce::Thread::sleep(5);
            stopped = rec.service();
        }
        const auto mix = readWavFile(onlySubfolder(base).getChildFile(K("믹스.wav")));
        const auto back = readWavFile(onlySubfolder(base).getChildFile(K("반주.wav")));
        report("recording: length limit -> stops, exact length, one line", err.isEmpty() && stopped && mix.length == 24000 && back.length == 24000
                   && rec.note().contains(K("한도")),
               "note='" + rec.note() + "' mix=" + juce::String(mix.length) + " backing=" + juce::String(back.length) + " (real limit "
                   + juce::String(Recorder(rig.e.recordTap()).maxFrames()) + " frames)");
    }
    {   // the device restarts (engine prepared again): files closed with complete headers
        const auto base = freshTestDir("restart");
        RecRig rig;
        Recorder rec(rig.e.recordTap());
        const auto err = rec.start(base, {}, true, rig.sr);
        rig.processed = 0;
        rig.run(0.5);
        rig.e.prepare(44100.0, 256);
        const bool stopped = rec.service();
        const auto mix = readWavFile(onlySubfolder(base).getChildFile(K("믹스.wav")));
        const auto raw = readWavFile(onlySubfolder(base).getChildFile(K("생목소리.wav")));
        report("recording: device restart -> stops, headers complete", err.isEmpty() && stopped && mix.length == rig.processed
                   && raw.length == rig.processed && rec.note().contains(K("장치")),
               "note='" + rec.note() + "' mix=" + juce::String(mix.length) + " raw=" + juce::String(raw.length) + " frames=" + juce::String(rig.processed));
    }
}

static void testRecordNamesAndSettings()
{
    const auto clean = Recorder::cleanName(K("곡<1>:\"A/B\\C|D?E*  끝. "));
    const auto folder = Recorder::folderName(juce::Time(2026, 11, 3, 21, 45, 1), K("노래 1"));
    AppSettings a;
    a.recordFolder = "C:\\Example\\rec";
    a.recordStems = false;
    a.recordKey = { 0x76, 2 };
    const auto b = AppSettings::fromVar(a.toVar());
    juce::var old;
    juce::JSON::parse("{\"version\":1,\"hotkeys\":{\"sing\":{\"vk\":120,\"mods\":0}}}", old);
    const auto c = AppSettings::fromVar(old);
    const bool ok = clean == K("곡1ABCDE 끝") && folder == K("2026-12-03_214501_노래 1") && b == a && c.recordKey.vk == 0x77
                    && c.recordStems && c.recordFolder.isEmpty();
    report("recording: folder names cleaned, settings saved, old files -> defaults", ok,
           "clean='" + clean + "' folder='" + folder + "' roundTrip=" + juce::String((int) (b == a)) + " oldKey=" + hotkeyToText(c.recordKey)
               + " oldStems=" + juce::String((int) c.recordStems));
}

// ------------------------------------------------------------------ sound levels: mic gain, voice volume, meters
static double rmsOf(const float* x, int n)
{
    double s = 0.0;
    for (int i = 0; i < n; ++i) s += (double) x[i] * x[i];
    return std::sqrt(s / juce::jmax(1, n));
}

static void testMicGain()
{
    // the same sine through two engines, 0 dB and -6 dB: the raw recording and the mic meter follow
    double rawRms[2] {}, meterDb[2] {};
    for (int k = 0; k < 2; ++k) {
        const auto base = freshTestDir(k == 0 ? "gain0" : "gain6");
        SingEngine e(false);
        AppSettings s;
        s.micGainDb = k == 0 ? 0.0f : -6.0f;
        s.reverb = 0.0f;
        e.applySettings(s);
        e.setGateThreshold(-200.0f);
        e.prepare(48000.0, 256);
        e.setMode(Mode::Sing);
        Recorder rec(e.recordTap());
        rec.start(base, {}, true, 48000.0);
        std::vector<float> in(256), l(256), r(256);
        int t = 0;
        for (int b = 0; b < 187; ++b) {
            for (auto& x : in) x = 0.2f * (float) std::sin(2.0 * kPi * 440.0 * t++ / 48000.0);
            e.processBlock(in.data(), l.data(), r.data(), 256, 0.0);
        }
        meterDb[k] = 20.0 * std::log10(e.meterPeak(SingEngine::MeterMic));
        rec.stop();
        const auto raw = readWavFile(onlySubfolder(base).getChildFile(K("생목소리.wav")));
        const int from = 4800;
        rawRms[k] = raw.ok ? rmsOf(raw.buf.getReadPointer(0) + from, (int) raw.length - from) : 0.0;
    }
    const double dRaw = 20.0 * std::log10(rawRms[1] / rawRms[0]);
    const double dMeter = meterDb[1] - meterDb[0];
    report("mic gain -6 dB: raw recording and mic meter 6 dB lower", std::abs(dRaw + 6.0) < 0.05 && std::abs(dMeter + 6.0) < 0.1,
           "raw " + juce::String(dRaw, 3) + " dB, mic meter " + juce::String(meterDb[0], 2) + " -> " + juce::String(meterDb[1], 2) + " dBFS ("
               + juce::String(dMeter, 3) + " dB)");
}

static void runVoice(float voiceDb, bool withMic, bool withMr, const juce::File& mrFile, std::vector<float>& outL)
{
    SingEngine e(false);
    AppSettings s;
    s.voiceVolumeDb = voiceDb;
    s.reverb = 0.3f;                    // lead + harmony + reverb all go through the voice volume
    s.harmony = true;
    s.mrVolume = 0.5f;
    e.applySettings(s);
    e.setGateThreshold(-200.0f);
    e.prepare(48000.0, 256);
    e.setMode(Mode::Sing);
    if (withMr) { e.mr().load(mrFile); e.mr().service(); e.mr().play(); }
    const int total = 48000 * 2;
    outL.assign((size_t) total, 0.0f);
    std::vector<float> in(256), r(256);
    for (int pos = 0; pos < total; pos += 256) {
        for (int i = 0; i < 256; ++i) in[(size_t) i] = 0.1f * (float) std::sin(2.0 * kPi * 329.6276 * (pos + i) / 48000.0);
        if (withMr) e.mr().service();
        e.processBlock(withMic ? in.data() : nullptr, outL.data() + pos, r.data(), 256, 0.0);
    }
}

static void testVoiceVolume()
{
    const auto mrFile = writeSineWav(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_vol_mr.wav"), 48000.0, 220.0, 0.3f, 3.0);
    std::vector<float> a, b, ma, mb;
    runVoice(0.0f, true, false, mrFile, a);
    runVoice(-6.0f, true, false, mrFile, b);
    const float g = juce::Decibels::decibelsToGain(-6.0f);
    double maxErr = 0.0, peakA = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        maxErr = juce::jmax(maxErr, (double) std::fabs(b[i] - g * a[i]));
        peakA = juce::jmax(peakA, (double) std::fabs(a[i]));
    }
    const double ratioDb = 20.0 * std::log10(rmsOf(b.data() + 24000, 72000) / rmsOf(a.data() + 24000, 72000));
    runVoice(0.0f, false, true, mrFile, ma);
    runVoice(-6.0f, false, true, mrFile, mb);
    double mrDiff = 0.0;
    for (size_t i = 0; i < ma.size(); ++i) mrDiff = juce::jmax(mrDiff, (double) std::fabs(mb[i] - ma[i]));
    const bool ok = std::abs(ratioDb + 6.0) < 0.05 && maxErr < 1.0e-5 && mrDiff == 0.0 && peakA > 0.01;
    report("voice volume -6 dB: lead + harmony + reverb 6 dB lower together, MR unchanged", ok,
           "voice " + juce::String(ratioDb, 3) + " dB, max |b - 0.501*a|=" + juce::String(20.0 * std::log10(juce::jmax(1.0e-12, maxErr)), 1)
               + " dBFS (peak " + juce::String(20.0 * std::log10(peakA), 1) + " dBFS), MR-only max diff=" + juce::String(mrDiff, 9));
    mrFile.deleteFile();
}

static void testGainStepNoClick()
{
    SingEngine e(false);
    AppSettings s;
    e.applySettings(s);
    e.setGateThreshold(-200.0f);
    e.prepare(48000.0, 256);
    e.setMode(Mode::Talk);   // talk: output = gained microphone
    const int total = 256 * 187;   // whole blocks only
    std::vector<float> in(256), l((size_t) total), r(256);
    for (int pos = 0; pos < total; pos += 256) {
        if (pos == 24064) e.setInputGainDb(-24.0f);   // a jump in the middle
        for (int i = 0; i < 256; ++i) in[(size_t) i] = 0.3f * (float) std::sin(2.0 * kPi * 440.0 * (pos + i) / 48000.0);
        e.processBlock(in.data(), l.data() + pos, r.data(), 256, 0.0);
    }
    double steady = 0.0, around = 0.0;
    for (int i = 1; i < total; ++i) {
        const double d = std::fabs(l[(size_t) i] - l[(size_t) i - 1]);
        if (i > 4800 && i < 24000) steady = juce::jmax(steady, d);
        if (i >= 24000 && i < 26000) around = juce::jmax(around, d);
    }
    const double after = rmsOf(l.data() + 29000, 18000) / rmsOf(l.data() + 4800, 18000);
    report("mic gain jump 0 -> -24 dB: no click (largest sample step not above the sine's own)", around <= steady * 1.01 && std::abs(20.0 * std::log10(after) + 24.0) < 0.1,
           "max step around the jump=" + juce::String(around, 5) + " steady sine max step=" + juce::String(steady, 5) + " level after="
               + juce::String(20.0 * std::log10(after), 2) + " dB");
}

static void testMeters()
{
    SingEngine e(false);
    AppSettings s;
    e.applySettings(s);
    e.setGateThreshold(-200.0f);
    e.prepare(48000.0, 256);
    e.setMode(Mode::Talk);
    std::vector<float> in(256), l(256), r(256);
    const float amp = juce::Decibels::decibelsToGain(-12.0f);
    int t = 0;
    for (int b = 0; b < 100; ++b) {
        for (auto& x : in) x = amp * (float) std::sin(2.0 * kPi * 997.0 * t++ / 48000.0);
        e.processBlock(in.data(), l.data(), r.data(), 256, 0.0);
    }
    double db[SingEngine::kMeters];
    for (int m = 0; m < SingEngine::kMeters; ++m) db[m] = 20.0 * std::log10(juce::jmax(1.0e-9f, e.meterPeak(m)));
    const int clipsBefore = e.clipCount(SingEngine::MeterMic) + e.clipCount(SingEngine::MeterSend);
    for (int b = 0; b < 20; ++b) {
        for (auto& x : in) x = 1.2f * (float) std::sin(2.0 * kPi * 997.0 * t++ / 48000.0);
        e.processBlock(in.data(), l.data(), r.data(), 256, 0.0);
    }
    const int micClips = e.clipCount(SingEngine::MeterMic), sendClips = e.clipCount(SingEngine::MeterSend);
    const bool ok = std::abs(db[SingEngine::MeterMic] + 12.0) < 0.5 && std::abs(db[SingEngine::MeterVoice] + 12.0) < 0.5
                    && std::abs(db[SingEngine::MeterSend] + 12.0) < 0.5 && db[SingEngine::MeterMr] < -100.0 && clipsBefore == 0
                    && micClips > 0 && sendClips > 0;
    report("meters: -12 dBFS sine reads -12 +-0.5 dB, over 0 dBFS lights the clip", ok,
           "mic=" + juce::String(db[0], 2) + " voice=" + juce::String(db[1], 2) + " MR=" + juce::String(db[2], 1) + " send=" + juce::String(db[3], 2)
               + " dBFS; clips before=" + juce::String(clipsBefore) + " after 1.2 peak: mic=" + juce::String(micClips) + " send=" + juce::String(sendClips));
}

static void testLevelSettings()
{
    AppSettings a;
    a.micGainDb = -7.0f;
    a.voiceVolumeDb = 3.0f;
    const auto b = AppSettings::fromVar(a.toVar());
    juce::var old;
    juce::JSON::parse("{\"version\":1,\"voice\":{\"reverb\":0.2}}", old);
    const auto c = AppSettings::fromVar(old);
    report("levels: mic gain / voice volume saved, old files -> 0 dB", b == a && c.micGainDb == 0.0f && c.voiceVolumeDb == 0.0f,
           "roundTrip=" + juce::String((int) (b == a)) + " old=" + juce::String(c.micGainDb) + "/" + juce::String(c.voiceVolumeDb));
}

// ------------------------------------------------------------------ 3rd round review: raw voice alignment,
// default folder, folder names, hotkey plan
static int bestLagOf(const float* a, const float* b, int from, int len, int maxLag)
{
    double best = -1.0e30;
    int lag = 9999;
    for (int l = -maxLag; l <= maxLag; ++l) {
        double acc = 0.0;
        for (int i = 0; i < len; ++i) acc += (double) a[from + i] * b[from + i + l];
        if (acc > best) { best = acc; lag = l; }
    }
    return lag;
}

static void testRawFollowsVoiceDelay()
{
    // three recordings with noise: talk only, sing only, talk -> sing -> talk while recording.
    // 생목소리 must line up with 목소리 (0 +-1 samples) in every part.
    struct Part { double from, len; };
    juce::String detail;
    bool ok = true;
    for (int caseNo = 0; caseNo < 3; ++caseNo) {
        const auto base = freshTestDir("rawalign" + juce::String(caseNo));
        RecRig rig;
        if (caseNo != 1) rig.e.setMode(Mode::Talk);
        rig.run(0.2);   // let the 40 ms mode fade settle before recording
        Recorder rec(rig.e.recordTap());
        rec.start(base, {}, true, rig.sr);
        std::vector<Part> parts;
        if (caseNo < 2) {
            rig.run(1.0);
            parts.push_back({ 0.2, 0.6 });
        } else {
            rig.run(0.6);
            rig.e.setMode(Mode::Sing);
            rig.run(0.6);
            rig.e.setMode(Mode::Talk);
            rig.run(0.6);
            parts = { { 0.1, 0.4 }, { 0.7, 0.4 }, { 1.3, 0.25 } };
        }
        rec.stop();
        const auto dir = onlySubfolder(base);
        const auto voice = readWavFile(dir.getChildFile(K("목소리.wav")));
        const auto raw = readWavFile(dir.getChildFile(K("생목소리.wav")));
        const char* names[3] = { "talk", "sing", "talk>sing>talk" };
        detail << names[caseNo] << ":";
        if (!voice.ok || !raw.ok || voice.length != raw.length) { ok = false; detail << " files?"; continue; }
        for (const auto& p : parts) {
            const int lag = bestLagOf(raw.buf.getReadPointer(0), voice.buf.getReadPointer(0), (int) (p.from * rig.sr),
                                      (int) (p.len * rig.sr), 1500);
            ok = ok && std::abs(lag) <= 1;
            detail << " " << lag;
        }
        detail << "  ";
    }
    // the switch blends the two delays with the voice's own 40 ms fade: no step in the raw file
    {
        const auto base = freshTestDir("rawclick");
        RecRig rig;
        rig.sine = true;
        rig.e.setMode(Mode::Talk);
        rig.run(0.2);
        Recorder rec(rig.e.recordTap());
        rec.start(base, {}, true, rig.sr);
        rig.run(0.5);
        rig.e.setMode(Mode::Sing);
        rig.run(0.5);
        rec.stop();
        const auto raw = readWavFile(onlySubfolder(base).getChildFile(K("생목소리.wav")));
        double steady = 0.0, around = 0.0;
        const int sw = (int) (0.5 * rig.sr) / rig.block * rig.block;
        for (int i = 1; raw.ok && i < (int) raw.length; ++i) {
            const double d = std::fabs(raw.buf.getSample(0, i) - raw.buf.getSample(0, i - 1));
            if (i > 2000 && i < sw - 2000) steady = juce::jmax(steady, d);
            if (i >= sw - 512 && i < sw + 4000) around = juce::jmax(around, d);
        }
        // a sine blended with its delayed copy: the step may grow by the fade's own slope (about 2 %)
        ok = ok && raw.ok && around <= steady * 1.05 && steady > 0.0;
        detail << "switch max step " << juce::String(around, 5) << " vs steady " << juce::String(steady, 5);
    }
    report("recording: 생목소리 has the voice's delay (talk 0, sing latency), switch follows the fade", ok, detail);
}

static void testDefaultRecordFolder()
{
    const auto home = freshTestDir("default");
    const auto music = home.getChildFile("Music");
    const auto odMusic = home.getChildFile("OneDrive/Music");
    const auto odRoot = odMusic.getParentDirectory().getFullPathName();
    const auto corpRoot = home.getChildFile("OneDrive - Corp");
    const auto prefixMusic = home.getChildFile("OneDriveMusic");
    const auto sub = K("방구석오인페 녹음");
    const auto a = Recorder::defaultFolderFor(music, home, { odRoot });
    const auto b = Recorder::defaultFolderFor(odMusic, home, { "", odRoot, "" });
    const auto c = Recorder::defaultFolderFor(corpRoot.getChildFile(K("음악")), home,
                                              { "", "", corpRoot.getFullPathName().toLowerCase() + "\\" });
    const auto d = Recorder::defaultFolderFor(odMusic, home, {});      // no OneDrive variables
    const auto e = Recorder::defaultFolderFor(juce::File(), home, {}); // no Music folder
    const auto f = Recorder::defaultFolderFor(prefixMusic, home, { odRoot });
    const auto g = Recorder::defaultFolderFor(music, home, { "relative\\path" });
    const bool ok = a == music.getChildFile(sub) && b == home.getChildFile(sub) && c == home.getChildFile(sub)
                    && d == odMusic.getChildFile(sub) && e == home.getChildFile(sub)
                    && f == prefixMusic.getChildFile(sub) && g == music.getChildFile(sub);
    report("recording: default folder = Music, but the user folder when Music is inside OneDrive", ok,
           "music=" + a.getFullPathName() + " onedrive=" + b.getFullPathName() + " business=" + c.getFullPathName() + " noVars="
               + d.getFullPathName() + " noMusic=" + e.getFullPathName() + " prefixOnly=" + f.getFullPathName());
}

static void testLegacyRecordFolder()
{
    const auto home = freshTestDir("legacy_default");
    const auto music = home.getChildFile("Music");
    const auto oldName = K("노래모드 녹음");
    const auto newName = K("방구석오인페 녹음");
    const auto oldMusic = music.getChildFile(oldName);
    const auto oldHome = home.getChildFile(oldName);
    const auto newMusic = music.getChildFile(newName);
    const auto newHome = home.getChildFile(newName);
    const auto oneDriveMusic = home.getChildFile("OneDrive/Music");
    const juce::StringArray oneDriveRoots { oneDriveMusic.getParentDirectory().getFullPathName() };

    report("recording: keep the legacy folder when the new default is absent",
           oldMusic.createDirectory().wasOk() && oldHome.createDirectory().wasOk()
               && Recorder::defaultFolderFor(music, home, {}) == oldMusic
               && Recorder::defaultFolderFor(oneDriveMusic, home, oneDriveRoots) == oldHome, "");
    report("recording: prefer the new folder when both defaults exist",
           newMusic.createDirectory().wasOk() && newHome.createDirectory().wasOk()
               && Recorder::defaultFolderFor(music, home, {}) == newMusic
               && Recorder::defaultFolderFor(oneDriveMusic, home, oneDriveRoots) == newHome, "");

    const auto musicWithFile = home.getChildFile("MusicWithFile");
    const auto oldFile = musicWithFile.getChildFile(oldName);
    report("recording: a file with the legacy name is ignored",
           musicWithFile.createDirectory().wasOk() && oldFile.replaceWithText("not a directory")
               && Recorder::defaultFolderFor(musicWithFile, home, {}) == musicWithFile.getChildFile(newName), "");

    Controller ctl(false, juce::File());
    const auto custom = home.getChildFile("Custom");
    ctl.settings().recordFolder = custom.getFullPathName();
    report("recording: a user-selected folder takes precedence", ctl.recordFolder() == custom, "");
}

static void testRecordFolderCollisions()
{
    const auto base = freshTestDir("names");
    SingEngine e(false);
    e.prepare(48000.0, 256);
    const juce::Time t(2026, 11, 3, 21, 45, 1);
    juce::StringArray made;
    juce::String err;
    const juce::String long80 = juce::String::repeatedString(K("가나다라마"), 16);
    for (const auto& song : { K("곡"), K("곡"), K("곡"), juce::String("<>:\"/\\|?*"), juce::String("Song. . "), long80, juce::String("CON") }) {
        Recorder rec(e.recordTap());
        err << rec.start(base, song, false, 48000.0, t);
        made.add(rec.folder().getFileName());
        rec.stop();
    }
    const bool ok = err.isEmpty() && made[0] == K("2026-12-03_214501_곡") && made[1] == K("2026-12-03_214501_곡_2")
                    && made[2] == K("2026-12-03_214501_곡_3") && made[3] == "2026-12-03_214501" && made[4] == "2026-12-03_214501_Song"
                    && made[5].length() == 18 + 40 && made[6] == "2026-12-03_214501_CON";
    for (int i = 0; i < made.size(); ++i) made.set(i, "'" + made[i] + "'");
    report("recording: same second -> _2, _3; forbidden characters, trailing dots, long names", ok,
           "err='" + err + "' folders=" + made.joinIntoString(" "));
}

static void testHotkeyPlan()
{
    const Hotkey f8 { 0x77, 0 }, f9 { 0x78, 0 }, f10 { 0x79, 0 }, ctrlF9 { 0x78, 2 };
    struct Case { Hotkey s, t, r; bool mode, rec, note; const char* what; };
    const Case cases[] = {
        { f9, f10, f8, true, true, false, "F9/F10/F8" },
        { f9, f10, f9, true, false, true, "rec=sing" },
        { f9, f10, f10, true, false, true, "rec=talk" },
        { f9, f9, f8, false, true, true, "sing=talk" },
        { f9, f9, f9, false, false, true, "all same" },
        { f9, f10, ctrlF9, true, true, false, "rec=Ctrl+F9" },
        { f9, f10, {}, true, false, false, "rec none" },
    };
    bool ok = true;
    juce::String detail;
    for (const auto& c : cases) {
        bool m = false, r = false;
        const auto note = Hotkeys::plan(c.s, c.t, c.r, m, r);
        const bool good = m == c.mode && r == c.rec && note.isNotEmpty() == c.note;
        ok = ok && good;
        detail << c.what << "=" << (m ? "M" : "-") << (r ? "R" : "-") << (note.isNotEmpty() ? "'" + note + "'" : juce::String()) << (good ? "" : "(!)") << " ";
    }
    report("hotkeys: a record key that repeats a mode key is left off, F9/F10 still registered", ok, detail);
}

static void testRecordKeyOutcome()
{
    juce::String rn, detail;
    bool ok = true;
    const Hotkey f9 { 0x78, 0 }, f10 { 0x79, 0 }, f8 { 0x77, 0 };
    // record key taken by another program: no sing/talk problem (no settings window), one record line
    auto p = Hotkeys::outcome(f9, f10, f8, true, true, false, rn);
    ok = ok && p.isEmpty() && rn.contains("F8");
    detail << "F8 taken -> mode='" << p << "' record='" << rn << "'; ";
    // a mode key taken: the sing/talk problem (settings window), record fine
    p = Hotkeys::outcome(f9, f10, f8, false, true, true, rn);
    ok = ok && p.isNotEmpty() && rn.isEmpty();
    detail << "F9 taken -> mode='" << p << "' record='" << rn << "'; ";
    // record key = sing key: record left off with its own line, modes fine
    p = Hotkeys::outcome(f9, f10, f9, true, true, false, rn);
    ok = ok && p.isEmpty() && rn.isNotEmpty();
    detail << "F8=F9 -> mode='" << p << "' record='" << rn << "'; ";
    p = Hotkeys::outcome(f9, f10, f8, true, true, true, rn);
    ok = ok && p.isEmpty() && rn.isEmpty();
    report("hotkeys: record key problem stays in the record row (sing/talk problems open the settings)", ok, detail);
}

static void testRecordNeedsDevice()
{
    const auto base = freshTestDir("nodevice");
    Controller ctl(false, juce::File());   // never opens a sound device
    ctl.settings().recordFolder = base.getFullPathName();
    const auto err = ctl.startRecording();
    const auto st = ctl.recordStatus();
    const int made = base.getNumberOfChildFiles(juce::File::findFilesAndDirectories);
    report("recording: no sound device open -> refused with one line, no folder or file made",
           err.isNotEmpty() && !ctl.isRecording() && made == 0 && st.note == err && st.problem && st.folder == juce::File(),
           "err='" + err + "' recording=" + juce::String((int) ctl.isRecording()) + " entries in the folder=" + juce::String(made));
}

// ------------------------------------------------------------------ voice changer
static bool realDsp() { return juce::String(SINGMODE_DSP_KIND) == "real"; }

// a synthetic vowel: harmonics of f0 shaped by three formants (roughly "a"), peak about 0.25
static float vowelSample(double f0, juce::int64 i, double sr = 48000.0)
{
    static const double fm[3] = { 750.0, 1150.0, 2600.0 }, bw[3] = { 90.0, 110.0, 160.0 }, amp[3] = { 1.0, 0.6, 0.25 };
    double y = 0.0;
    for (int h = 1; h * f0 < 5000.0; ++h) {
        const double f = h * f0;
        double a = 0.35 / h;   // a falling source
        for (int k = 0; k < 3; ++k) a += amp[k] * 0.25 / (1.0 + std::pow((f - fm[k]) / bw[k], 2.0)) / h;
        y += a * std::sin(2.0 * kPi * f * (double) i / sr);
    }
    return (float) (0.25 * y);
}

struct VcRig {
    SingEngine e { false };
    AppSettings s;
    std::vector<float> in, l, r;
    int block = 256;
    juce::int64 t = 0;
    double vowelHz = 0.0;   // 0 = a 0.2 sine of 220 Hz, else a vowel at this pitch
    float gain = 1.0f;      // input scale (quiet / loud speaking)
    explicit VcRig(Mode m)
    {
        s.reverb = 0.0f;
        s.gateThresholdDb = -90.0f;   // quiet test inputs must not be gated
        s.tune.key = 0;
        s.tune.scale = singdsp::Scale::Major;
        singdsp::applyScale(s.tune);
        e.applySettings(s);
        e.setGateThreshold(-200.0f);
        e.prepare(48000.0, block);
        e.setMode(m);
        e.prepare(48000.0, block);
        in.resize((size_t) block);
        l.resize((size_t) block);
        r.resize((size_t) block);
    }
    void apply() { e.applySettings(s); }
    float input(juce::int64 i) const
    {
        return gain * (vowelHz > 0.0 ? vowelSample(vowelHz, i) : 0.2f * (float) std::sin(2.0 * kPi * 220.0 * (double) i / 48000.0));
    }
    // returns the output (left; right into outR when given) of whole blocks
    std::vector<float> run(double seconds, std::vector<float>* outR = nullptr)
    {
        std::vector<float> out;
        const int blocks = (int) (seconds * 48000.0 / block);
        for (int b = 0; b < blocks; ++b) {
            for (auto& x : in) x = input(t++);
            e.processBlock(in.data(), l.data(), r.data(), block, 0.0);
            out.insert(out.end(), l.begin(), l.end());
            if (outR) outR->insert(outR->end(), r.begin(), r.end());
        }
        return out;
    }
};

static void testVoicePresetParams()
{
    juce::String detail;
    bool ok = true;
    {   // talk mode, "여자 목소리" (낮은 편) + 높이 +2, 굵기 0.9
        VcRig g(Mode::Talk);
        g.s.tune.transpose = 3;
        g.s.voicePreset = "female";
        g.s.voiceAdjust["female"] = { 2, 0.9f };
        g.apply();
        g.run(0.5);
        const auto& v = g.e.appliedVoiceForTest();
        const auto& p = voiceVariant(voicePresets()[(size_t) voicePresetIndex("female")], false);
        const float wantThroat = juce::jlimit(0.5f, 2.0f, p.throat * 0.9f);   // 굵기 is a ratio to the preset's own throat
        const bool good = v.changer && !v.talk.snap && v.talk.transpose == p.transpose + 2 && std::abs(v.talk.throat - wantThroat) < 1e-6f
                          && std::abs(v.sing.throat - wantThroat) < 1e-6f
                          && v.talk.formant == p.formant && v.color.bypass == p.color.bypass && v.color.outGainDb == p.color.outGainDb
                          && v.sing.snap && v.sing.transpose == 3 + p.transpose + 2 && v.harmony.transpose == v.sing.transpose
                          && g.e.voiceLatencySamples() == g.e.latencySamples() && !g.e.voiceFadeBusyForTest()
                          && std::abs(g.e.changerMixForTest() - 1.0f) < 1e-6f;
        ok = ok && good;
        detail << "female(low)+2/x0.9: talk snap=" << (int) v.talk.snap << " tr=" << v.talk.transpose << " throat=" << v.talk.throat
               << " (preset " << p.throat << ")"
               << " | sing snap=" << (int) v.sing.snap << " tr=" << v.sing.transpose << " harmony tr=" << v.harmony.transpose
               << " talkLatency=" << g.e.voiceLatencySamples() << (good ? "" : " (!)") << "; ";
        g.s.voiceHigh = true;   // "내 목소리: 높은 편" -> the table's other variant
        g.apply();
        g.run(0.5);
        const auto& w = g.e.appliedVoiceForTest();
        const auto& q = voiceVariant(voicePresets()[(size_t) voicePresetIndex("female")], true);
        const bool good2 = w.talk.transpose == q.transpose + 2 && q.transpose != p.transpose;
        ok = ok && good2;
        detail << "high voice: tr=" << w.talk.transpose << (good2 ? "" : " (!)") << "; ";
    }
    {   // sing mode: transpose sum clipped to +-12
        VcRig g(Mode::Sing);
        g.s.tune.transpose = 8;
        g.s.voicePreset = "helium";   // +8 (low voice)
        g.apply();
        g.run(0.5);
        const auto v = g.e.appliedVoiceForTest();
        const auto& p = voiceVariant(voicePresets()[(size_t) voicePresetIndex("helium")], false);
        g.s.tune.transpose = -6;
        g.s.voicePreset = "giant";    // -7 (low voice)
        g.apply();
        g.run(0.5);
        const auto w = g.e.appliedVoiceForTest();
        const bool good = v.sing.transpose == 12 && v.harmony.transpose == 12 && v.sing.formant == p.formant && w.sing.transpose == -12
                          && w.harmony.transpose == -12;
        ok = ok && good;
        detail << "helium 8+8 -> " << v.sing.transpose << ", giant -6-7 -> " << w.sing.transpose << (good ? "" : " (!)") << "; ";
    }
    {   // robot: talk holds one note, sing keeps the melody (song's scale, no locked note) with the colour
        VcRig g(Mode::Sing);
        g.s.voicePreset = "robot";
        g.apply();
        g.run(0.5);
        const auto& v = g.e.appliedVoiceForTest();
        int talkNotes = 0, singNotes = 0;
        for (bool b : v.talk.noteEnabled) talkNotes += b ? 1 : 0;
        for (bool b : v.sing.noteEnabled) singNotes += b ? 1 : 0;
        const bool good = v.talk.snap && talkNotes == 1 && v.talk.retuneSpeed == 0.0f && v.sing.snap && singNotes == 7
                          && v.sing.noteEnabled == g.s.tune.noteEnabled && !v.color.bypass && v.color.ringHz > 0.0f;
        ok = ok && good;
        detail << "robot: talk snap=" << (int) v.talk.snap << " notes=" << talkNotes << " | sing notes=" << singNotes << " (C major)"
               << " ring=" << v.color.ringHz << " Hz" << (good ? "" : " (!)") << "; ";
    }
    {   // original again: nothing changed anywhere, talk path back to the plain voice
        VcRig g(Mode::Talk);
        g.s.voicePreset = "phone";
        g.apply();
        g.run(0.5);
        g.s.voicePreset = "original";
        g.apply();
        g.run(0.5);
        const auto& v = g.e.appliedVoiceForTest();
        const bool good = !v.changer && v.color.bypass && v.sing.transpose == 0 && g.e.voiceLatencySamples() == 0 && g.e.changerMixForTest() == 0.0f;
        ok = ok && good;
        detail << "back to original: changer=" << (int) v.changer << " talkLatency=" << g.e.voiceLatencySamples() << (good ? "" : " (!)") << "; ";
    }
    {   // the list: original + 12 presets of the core's table, grouped people / characters / devices
        const auto& list = voicePresets();
        juce::StringArray ids;
        bool grouped = list[0].table == nullptr;
        for (size_t i = 1; i < list.size(); ++i) {
            ids.add(list[i].id);
            grouped = grouped && list[i].table != nullptr && list[i].group >= list[i - 1].group;
        }
        const bool good = list.size() == 13 && grouped && ids.joinIntoString(",") == "female,male,child,giant,helium,robot,monster,alien,phone,radio,megaphone,cave";
        ok = ok && good;
        detail << "list=" << (int) list.size() << " (" << ids.joinIntoString(",") << ")" << (good ? "" : " (!)");
    }
    report("voice changer: preset table (dsp/tools/voice_presets.h) + 조절 + 내 목소리 -> TuneParams / ColorParams / harmony", ok, detail);
}

static void testVoiceChangerTalkExact()
{
    // original after a preset: once the fade is over the talk output is the same, sample for sample, as an
    // engine that never had a preset (the changer is not running; the plain voice goes straight through)
    VcRig a(Mode::Talk), c(Mode::Talk);
    c.s.voicePreset = "phone";
    c.apply();
    c.run(0.5);
    c.s.voicePreset = "original";
    c.apply();
    c.run(0.5);
    a.run(0.5);
    a.run(0.5);   // same number of blocks as c
    const auto x = a.run(0.5), z = c.run(0.5);
    double maxErr = 0.0;
    for (size_t i = 0; i < x.size(); ++i) maxErr = juce::jmax(maxErr, std::fabs((double) x[i] - (double) z[i]));
    report("voice changer: back to original = same output as never changed (talk mode)", maxErr == 0.0,
           "after phone -> original max diff=" + juce::String(maxErr, 9));
}

// click measure: the largest second difference (what a click adds) right after a switch, against
// the larger of the settled values before and after it
static double maxD2(const std::vector<float>& y, size_t from, size_t to)
{
    double m = 0.0;
    for (size_t i = juce::jmax<size_t>(2, from); i < juce::jmin(to, y.size()); ++i)
        m = juce::jmax(m, (double) std::fabs(y[i] - 2.0f * y[i - 1] + y[i - 2]));
    return m;
}

static void testVoiceChangerNoClick()
{
    juce::String detail;
    bool ok = true;
    const char* steps[6] = { "female", "robot", "cave", "male", "megaphone", "original" };
    for (int mi = 0; mi < 2; ++mi) {
        const Mode m = mi == 0 ? Mode::Talk : Mode::Sing;
        VcRig g(m);
        g.vowelHz = 146.83;   // D3 (in C major)
        std::vector<float> y = g.run(0.6);
        double worstRatio = 0.0, worstStep = 0.0;
        juce::String worstAt;
        for (const char* id : steps) {
            const size_t at = y.size();
            const double before = maxD2(y, at - 4800, at);
            g.s.voicePreset = id;
            g.apply();
            const auto z = g.run(0.6);
            y.insert(y.end(), z.begin(), z.end());
            const double after = maxD2(y, y.size() - 4800, y.size());
            const double trans = maxD2(y, at, at + 14400);   // the 300 ms around the change
            const double ratio = trans / juce::jmax(before, after, 1.0e-9);
            double step = 0.0;
            for (size_t i = at; i < at + 14400; ++i) step = juce::jmax(step, (double) std::fabs(y[i] - y[i - 1]));
            if (ratio > worstRatio) { worstRatio = ratio; worstAt = id; }
            worstStep = juce::jmax(worstStep, step);
        }
        const bool good = worstRatio <= 1.5 && !g.e.voiceFadeBusyForTest();
        ok = ok && good;
        detail << (mi == 0 ? "talk" : "sing") << ": worst click ratio=" << juce::String(worstRatio, 2) << " (at " << worstAt
               << ", 1 = no more than the settled sound) largest sample step=" << juce::String(worstStep, 4) << (good ? "" : " (!)") << "; ";
    }
    report("voice changer: switching 6 presets on and off makes no click (talk: crossfade to the plain voice, sing: short dip)", ok, detail);
}

// first sample whose magnitude passes thr
static int onsetOf(const float* x, int n, float thr)
{
    for (int i = 0; i < n; ++i)
        if (std::fabs(x[i]) > thr) return i;
    return -1;
}

static void testVoiceChangerRawAndLatency()
{
    // talk mode recording: silence, then a vowel. 생목소리 = the original voice with the voice path's delay
    // (0 original, the changer's latency with a preset); 목소리 = the changed voice, starting with it
    juce::String detail;
    bool ok = true;
    for (int k = 0; k < 2; ++k) {
        const auto base = freshTestDir(k == 0 ? "vc_raw0" : "vc_raw1");
        VcRig g(Mode::Talk);
        if (k == 1) {   // choose the preset and let its fade finish in silence (nothing left in the delay lines)
            g.s.voicePreset = "female";
            g.apply();
            std::fill(g.in.begin(), g.in.end(), 0.0f);
            for (int b = 0; b < 100; ++b) g.e.processBlock(g.in.data(), g.l.data(), g.r.data(), g.block, 0.0);
        }
        Recorder rec(g.e.recordTap());
        rec.start(base, {}, true, 48000.0);
        // 0.3 s silence then the vowel
        const int lead = 14336;   // 56 blocks
        int pos = 0;
        for (int b = 0; b < 300; ++b) {
            for (int i = 0; i < g.block; ++i, ++pos) g.in[(size_t) i] = pos < lead ? 0.0f : vowelSample(130.81, pos - lead);
            g.e.processBlock(g.in.data(), g.l.data(), g.r.data(), g.block, 0.0);
        }
        rec.stop();
        const auto dir = onlySubfolder(base);
        const auto raw = readWavFile(dir.getChildFile(K("생목소리.wav")));
        const auto voice = readWavFile(dir.getChildFile(K("목소리.wav")));
        const auto mix = readWavFile(dir.getChildFile(K("믹스.wav")));
        const int n = raw.ok ? (int) raw.length : 0;
        int inOn = 0;   // where the vowel itself first passes the threshold
        while (std::fabs(vowelSample(130.81, inOn)) <= 0.01f) ++inOn;
        const int rawOn = raw.ok ? onsetOf(raw.buf.getReadPointer(0), n, 0.01f) - lead : -1;
        const int voiceOn = voice.ok ? onsetOf(voice.buf.getReadPointer(0), (int) voice.length, 0.01f) - lead : -1;
        // the raw stem is the plain input: equal to it, sample for sample, at its delay
        double rawErr = 0.0;
        const int want = g.e.voiceLatencySamples();
        if (raw.ok)
            for (int i = lead + want; i < n; ++i) rawErr = juce::jmax(rawErr, std::fabs((double) raw.buf.getSample(0, i) - vowelSample(130.81, i - want - lead)));
        const bool sameLen = mix.ok && voice.ok && raw.ok && mix.length == voice.length && voice.length == raw.length;
        const bool good = sameLen && rawOn - inOn == want && rawErr < 1.0e-6 && std::abs(voiceOn - inOn - want) <= 96;   // the changed voice starts within 2 ms of it
        ok = ok && good;
        detail << (k == 0 ? "original" : "female") << ": raw starts at +" << rawOn - inOn << " (raw = input exactly, err " << juce::String(rawErr, 8)
               << ") voice starts at +" << voiceOn - inOn << " (voice path delay " << want << ") lengths " << (int) mix.length << "/" << (int) voice.length
               << "/" << (int) raw.length << (good ? "" : " (!)") << "; ";
    }
    // the controller's numbers: latency shown and the other program's sound alignment follow the preset in talk mode
    Controller ctl(false, juce::File());
    ctl.setMode(Mode::Talk);
    const double off = ctl.latency().processMs, offAuto = ctl.loopStatus().autoDelayMs;
    ctl.settings().voicePreset = "female";
    ctl.settingsChanged();
    const double on = ctl.latency().processMs, onAuto = ctl.loopStatus().autoDelayMs;
    ctl.setMode(Mode::Sing);
    const double sing = ctl.latency().processMs;
    const double lat = 1000.0 * ctl.engine().latencySamples() / ctl.engine().sampleRate();
    const bool good = off == 0.0 && lat > 0.0 && std::abs(on - lat) < 1e-9 && std::abs(onAuto - offAuto - lat) < 1e-9 && std::abs(sing - lat) < 1e-9;
    ok = ok && good;
    detail << "controller talk processMs " << off << " -> " << on << " ms with a preset (beat alignment " << offAuto << " -> " << onAuto
           << " ms), sing " << sing << " ms" << (good ? "" : " (!)");
    report("voice changer: 생목소리 / 목소리 / latency shown / beat alignment follow the talk-mode preset (samples)", ok, detail);
}

static void testVoiceSettings()
{
    AppSettings a;
    a.voicePreset = "robot";
    a.voiceHigh = true;
    a.voiceAdjust["robot"] = { -3, 1.0f };
    a.voiceAdjust["child"] = { 1, 0.7f };
    const auto b = AppSettings::fromVar(a.toVar());
    juce::var old, bad;
    juce::JSON::parse("{\"version\":1,\"voice\":{\"reverb\":0.2}}", old);
    juce::JSON::parse("{\"version\":1,\"voiceChanger\":{\"preset\":\"someone\",\"adjust\":{\"someone\":{\"pitch\":3},\"male\":{\"pitch\":40},"
                      "\"giant\":{\"throatScale\":9}}}}", bad);
    const auto c = AppSettings::fromVar(old), d = AppSettings::fromVar(bad);
    const bool ok = b == a && b.voiceHigh && b.voiceAdjustFor("child").throatScale == 0.7f && c.voicePreset == "original" && !c.voiceHigh
                    && c.voiceAdjust.empty() && d.voicePreset == "original" && d.voiceAdjust.size() == 2 && d.voiceAdjustFor("male").pitch == 12
                    && d.voiceAdjustFor("giant").throatScale == 2.0f;
    report("voice changer settings: preset, 내 목소리, 조절 per preset saved; old files and unknown presets -> 원래 목소리", ok,
           "roundTrip=" + juce::String((int) (b == a)) + " old='" + c.voicePreset + "' unknown='" + d.voicePreset + "' male pitch clamp="
               + juce::String(d.voiceAdjustFor("male").pitch));
}

// first-run device choice without any device: names are injected (no PC-specific names)
static void testDeviceChoice()
{
    const juce::String mic = juce::String::fromUTF8("마이크(USB Audio Device)"), cam = "Microphone (Webcam)";
    const juce::String cableOut = "CABLE Output (VB-Audio Virtual Cable)", cableIn = "CABLE Input (VB-Audio Virtual Cable)";
    const juce::String steam = "Steam Streaming Microphone", vm = "Voicemeeter Out B1 (VB-Audio Voicemeeter VAIO)";
    const juce::String stereoMix = juce::String::fromUTF8("스테레오 믹스(내장 오디오)");
    struct Case { const char* what; juce::StringArray ins; juce::String def, send, want; };
    const Case cases[] = {
        { "default is a real mic", { cableOut, mic, cam }, cam, cableIn, cam },
        { "default is the cable -> first real", { cableOut, steam, mic, cam }, cableOut, cableIn, mic },
        { "default missing from list -> first real", { steam, cam }, mic, cableIn, cam },
        { "default is Steam / Voicemeeter / Stereo Mix -> first real", { steam, vm, stereoMix, mic }, stereoMix, cableIn, mic },
        { "only virtual inputs -> none", { cableOut, steam, vm }, cableOut, cableIn, {} },
        { "empty list -> none", {}, {}, {}, {} },
        { "no send chosen yet", { mic }, mic, {}, mic },
    };
    bool ok = true;
    juce::String detail;
    for (auto& c : cases) {
        const auto got = AudioIO::chooseMicrophone(c.ins, c.def, c.send);
        if (got != c.want) { ok = false; detail << c.what << ": got '" << got << "' "; }
    }
    // first run (nothing saved): virtual microphones of other programs are skipped; with no real
    // microphone the Windows default stays (never the device hearing the send); a saved name is kept
    const juce::String sonar = "Microphone (SteelSeries Sonar - Microphone)", voicemod = "Microphone (Voicemod Virtual Audio Device (WDM))",
                       usb = "Microphone (USB Microphone)", nv = "Microphone (NVIDIA Broadcast)", indicator = "Microphone (Indicator Audio)";
    struct First { const char* what; juce::String saved; juce::StringArray ins; juce::String def, send, want; };
    const First firsts[] = {
        { "default Sonar (virtual), USB mic, Voicemod -> USB mic", {}, { sonar, usb, voicemod }, sonar, cableIn, usb },
        { "default is a real mic", {}, { sonar, cam, usb }, cam, cableIn, cam },
        { "all virtual -> Windows default kept", {}, { sonar, voicemod, nv, cableOut }, voicemod, cableIn, voicemod },
        { "all virtual, default hears the send -> next one", {}, { cableOut, sonar }, cableOut, cableIn, sonar },
        { "empty list -> none", {}, {}, {}, cableIn, {} },
        { "saved name kept (even a virtual one)", sonar, { sonar, usb }, usb, cableIn, sonar },
        { "saved name kept (not plugged in)", "Microphone (Old Mic)", { usb }, usb, cableIn, "Microphone (Old Mic)" },
        { "short words stand alone: Indicator is not NDI", {}, { sonar, indicator }, sonar, cableIn, indicator },
    };
    for (auto& c : firsts) {
        const auto got = AudioIO::firstRunMicrophone(c.saved, c.ins, c.def, c.send);
        if (got != c.want) { ok = false; detail << c.what << ": got '" << got << "' "; }
    }
    for (const char* v : { "Line (Wave Link Stream)", "Microphone (Krisp Microphone)", "NDI Webcam Input", "OBS Virtual Camera Audio",
                           "Microphone (Voicemod Virtual Audio Device (WDM))" })
        if (!AudioIO::isVirtualDevice(v)) { ok = false; detail << "not virtual: " << v << " "; }
    for (const char* v : { "Microphone (Built-in Audio)", "Headset Microphone", "Microphone (Indicator Audio)", "Microphone (Observation Audio)" })
        if (AudioIO::isVirtualDevice(v)) { ok = false; detail << "wrongly virtual: " << v << " "; }
    // tests that play sound: virtual output only, CABLE Input before Steam; loop capture follows it
    const juce::StringArray outs1 { "Speakers (Built-in Audio)", steam, cableIn }, outs2 { "Speakers", steam }, outs3 { "Speakers", "Headphones" };
    const auto o1 = AudioIO::chooseTestOutput(outs1), o2 = AudioIO::chooseTestOutput(outs2), o3 = AudioIO::chooseTestOutput(outs3);
    const juce::StringArray ins { mic, steam, cableOut };
    ok = ok && o1 == cableIn && o2 == steam && o3.isEmpty() && AudioIO::findLoopCapture(ins, o1) == cableOut
         && AudioIO::findLoopCapture(ins, o2) == steam && AudioIO::findLoopCapture(ins, "Speakers").isEmpty()
         && AudioIO::isVirtualDevice(stereoMix) && !AudioIO::isVirtualDevice(mic);
    detail << "test out: '" << o1 << "' / '" << o2 << "' / '" << o3 << "'";
    report("first-run mic = Windows default unless virtual (Sonar, Voicemod, ...), saved name kept; test output virtual only (names injected)",
           ok, detail);
}

// ---- real core only: what the presets do to a voice
static double centsOf(double hz, double ref) { return 1200.0 * std::log2(hz / ref); }

static void testVoiceChangerMeasureTalk()
{
    if (!realDsp()) { report("voice changer (real core): talk-mode pitch / level per preset", true, "skipped: stub"); return; }
    // a low speaking voice (the "낮은 편" variants) at 134 Hz: output pitch = input + the preset's move
    // (robot: held on its note), level against the dry voice
    const double f0 = 134.0;
    juce::String detail;
    bool ok = true;
    VcRig dry(Mode::Talk);
    dry.vowelHz = f0;
    dry.run(0.5);
    const auto d = dry.run(1.0);
    const double dryRms = rmsOf(d.data(), (int) d.size());
    const auto& list = voicePresets();
    for (size_t k = 1; k < list.size(); ++k) {
        VcRig g(Mode::Talk);
        g.vowelHz = f0;
        g.s.voicePreset = list[k].id;
        g.apply();
        g.run(0.8);
        const auto y = g.run(1.0);
        const auto& v = voiceVariant(list[k], false);
        double want = f0 * std::pow(2.0, v.transpose / 12.0);
        if (v.lockNote >= 0) {   // nearest octave of the locked pitch class
            const double midi = 69.0 + 12.0 * std::log2(f0 / 440.0);
            double best = 1e9;
            for (int oct = -2; oct <= 8; ++oct) {
                const double m = v.lockNote + 12.0 * oct;
                if (std::abs(m - midi) < std::abs(best - midi)) best = m;
            }
            want = 440.0 * std::pow(2.0, (best - 69.0) / 12.0);
        }
        const double got = peakHz(y.data() + 4800, 24000, 48000.0, want * 0.95, want * 1.05);
        const double c = centsOf(got, want);
        // level vs the dry voice at input RMS -42 / -22 / -13 dBFS, every preset (drive ones included): +-2 dB
        juce::String lv;
        bool levelOk = true;
        for (const double L : { -42.0, -22.0, -13.0 }) {
            VcRig q(Mode::Talk);
            q.vowelHz = f0;
            q.gain = (float) (std::pow(10.0, L / 20.0) / dryRms);
            q.s.voicePreset = list[k].id;
            q.apply();
            q.run(0.8);
            const auto z = q.run(1.0);
            const double lvl = 20.0 * std::log10(rmsOf(z.data(), (int) z.size()) / std::pow(10.0, L / 20.0));
            levelOk = levelOk && std::abs(lvl) <= 2.0;
            lv << (lv.isEmpty() ? "" : "/") << juce::String(lvl, 1);
        }
        const bool good = std::abs(c) < 15.0 && levelOk;
        ok = ok && good;
        detail << list[k].id << " " << (v.transpose >= 0 ? "+" : "") << v.transpose << ": " << juce::String(c, 1) << " c, " << lv
               << " dB" << (v.color.drive > 0.0f ? "(drive)" : "") << (good ? "" : " (!)") << "; ";
    }
    report("voice changer (real core): talk-mode pitch (cents from input + move) / level vs dry at -42/-22/-13 dBFS (+-2 dB) per preset",
           ok, detail);
}

static void testVoiceChangerMeasureSing()
{
    if (!realDsp()) { report("voice changer (real core): sing mode lead + harmony", true, "skipped: stub"); return; }
    // auto-tune C major, E3 sung; harmony: a third above hard left, a fifth above hard right.
    // lead = E3 + the preset's move; voices stay 300 / 700 cents above it
    juce::String detail;
    bool ok = true;
    for (const char* id : { "original", "female", "male" }) {   // original = the harmonizer's own intervals, for comparison
        VcRig g(Mode::Sing);
        g.vowelHz = 164.81;
        g.s.harmony = true;
        g.s.harmonyVoices[0] = { true, 2, -6.0f, -1.0f };
        g.s.harmonyVoices[1] = { true, 4, -6.0f, 1.0f };
        g.s.voicePreset = id;
        g.apply();
        g.run(1.0);
        std::vector<float> rr;
        const auto ll = g.run(1.0, &rr);
        const int mv = voiceVariant(voicePresets()[(size_t) voicePresetIndex(id)], false).transpose;
        const double lead0 = 164.8138 * std::pow(2.0, mv / 12.0);
        // lead is in both sides; L - R = third - fifth: measure each voice on its own side
        const double lead = peakHz(rr.data() + 4800, 24000, 48000.0, lead0 * 0.96, lead0 * 1.04);
        const double h3 = peakHz(ll.data() + 4800, 24000, 48000.0, lead0 * 1.15, lead0 * 1.23);   // + 300 c
        const double h5 = peakHz(rr.data() + 4800, 24000, 48000.0, lead0 * 1.45, lead0 * 1.55);   // + 700 c
        const double cl = centsOf(lead, lead0), i3 = centsOf(h3, lead), i5 = centsOf(h5, lead);
        const bool good = std::abs(cl) < 10.0 && std::abs(i3 - 300.0) <= 6.5 && std::abs(i5 - 700.0) <= 6.5;
        ok = ok && good;
        detail << id << " (" << (mv >= 0 ? "+" : "") << mv << "): lead " << juce::String(cl, 1) << " c from target, third "
               << juce::String(i3, 1) << " c, fifth " << juce::String(i5, 1) << " c" << (good ? "" : " (!)") << "; ";
    }
    report("voice changer (real core): sing mode, auto-tune + preset move on the lead, harmony 300 / 700 cents kept", ok, detail);
}

static void testVoiceChangerCpu()
{
    // whole engine per 480-sample block: talk preset path + sing path with 2 harmony voices + recording
    const auto base = freshTestDir("vc_cpu");
    SingEngine e(false);
    AppSettings s;
    s.tune.key = 0;
    s.tune.scale = singdsp::Scale::Major;
    singdsp::applyScale(s.tune);
    s.harmony = true;
    s.harmonyVoices[0] = { true, 2, -6.0f, -1.0f };
    s.harmonyVoices[1] = { true, 4, -6.0f, 1.0f };
    s.voicePreset = "cave";
    e.applySettings(s);
    e.setGateThreshold(-200.0f);
    e.prepare(48000.0, 480);
    e.setMode(Mode::Sing);
    Recorder rec(e.recordTap());
    rec.start(base, {}, true, 48000.0);
    std::vector<float> in(480), l(480), r(480);
    double worst = 0.0, sum = 0.0;
    int blocks = 0;
    juce::int64 t = 0;
    for (int b = 0; b < 1000; ++b) {   // 10 s; the mode switches every 2 s so both paths are timed
        if (b % 200 == 100) e.setMode(e.mode() == Mode::Sing ? Mode::Talk : Mode::Sing);
        for (auto& x : in) x = vowelSample(164.81, t++);
        while (e.recordTap().queued() > e.recordTap().capacity() / 2) juce::Thread::sleep(1);
        const auto t0 = juce::Time::getHighResolutionTicks();
        e.processBlock(in.data(), l.data(), r.data(), 480, 0.0);
        const double ms = 1000.0 * juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - t0);
        if (b >= 10) { worst = juce::jmax(worst, ms); sum += ms; ++blocks; }
    }
    rec.stop();
    report("voice changer: processing time per 480-sample block (preset + auto-tune + 2 harmony voices + recording)", worst < 5.0,
           juce::String(SINGMODE_DSP_KIND) + ": worst " + juce::String(worst, 3) + " ms, mean " + juce::String(sum / juce::jmax(1, blocks), 3)
               + " ms (block = 10 ms)");
}

// ------------------------------------------------------------------ 키 조절 (key shift of the MR / harmony track)
static const bool kStubDsp = juce::String(SINGMODE_DSP_KIND) == "stub";   // stub MusicShifter: delay only, x0.5 when moved

static void testKeyShiftSongs()
{
    const auto dir = freshTestDir("keyshift_songs");
    const auto f = dir.getChildFile("songs.json");
    // an older file (no keyShift) and out-of-range values written by hand
    f.replaceWithText(R"({"version":1,"songs":[{"id":"a","title":"A","mr":"a.wav","harmony":"","key":5,"scale":1},)"
                      R"({"id":"b","title":"B","mr":"b.wav","harmony":"","key":2,"scale":1,"keyShift":9},)"
                      R"({"id":"c","title":"C","mr":"c.wav","harmony":"","key":2,"scale":2,"keyShift":-20}]})");
    SongLibrary lib;
    const bool loaded = lib.load(f);
    const bool old = loaded && lib.songs.size() == 3 && lib.songs[0].keyShift == 0;
    const bool clamped = old && lib.songs[1].keyShift == 6 && lib.songs[2].keyShift == -6;
    lib.songs[0].keyShift = -3;
    const bool saved = lib.save(f);
    SongLibrary back;
    back.load(f);
    const bool round = saved && back.songs.size() == 3 && back.songs[0].keyShift == -3 && back.songs[0] == lib.songs[0]
                       && f.loadFileAsString().contains("\"keyShift\"");
    report("songs.json keyShift: old file reads 0, out of range clamped to -6..6, round trip", old && clamped && round,
           "old=" + juce::String((int) old) + " clamped=" + juce::String((int) clamped) + " roundTrip=" + juce::String((int) round));

    struct Case { int key, shift, want; };
    const Case cases[] = { { 5, 2, 7 }, { 5, 0, 5 }, { 1, -3, 10 }, { 0, -6, 6 }, { 11, 6, 5 }, { 10, 4, 2 }, { 0, -1, 11 }, { 3, -12, 3 } };
    int bad = 0;
    juce::String detail;
    for (const auto& c : cases) {
        const int got = Song::effectiveKey(c.key, c.shift);
        if (got != c.want) ++bad;
        detail << c.key << (c.shift >= 0 ? "+" : "") << c.shift << "=" << got << " ";
    }
    const bool clampOk = Song::clampKeyShift(7) == 6 && Song::clampKeyShift(-7) == -6 && Song::clampKeyShift(3) == 3;
    report("effective key = (key + shift) mod 12, negative and past 12; clamp -6..6", bad == 0 && clampOk, detail + "clamp=" + juce::String((int) clampOk));
    dir.deleteRecursively();
}

// a stereo file whose samples are never 0 (so "nothing" is easy to tell from "quiet")
static juce::File writeRampWav(const juce::File& f, double sr, int frames, int period)
{
    std::vector<float> v((size_t) frames);
    for (int i = 0; i < frames; ++i) v[(size_t) i] = 0.1f + (float) (i % period) / (float) (period * 3);
    return writeWav(f, sr, v);
}

static void testKeyShiftBuffer()
{
    // whole-buffer shift: same length and timeline (the delay is cut, the tail flushed), also shorter than the delay
    juce::String detail;
    bool ok = true;
    for (const int n : { 1000, 4096, 10007, 48000 }) {
        juce::AudioBuffer<float> in(2, n), out, same;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i) in.setSample(c, i, (c == 0 ? 0.3f : -0.2f) + 0.0001f * (float) (i % 501));
        const bool r1 = MrPlayer::shiftBuffer(in, out, 48000.0, 3);
        const bool r0 = MrPlayer::shiftBuffer(in, same, 48000.0, 0);
        int moved = 0, exact0 = 0;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i) {
                if (kStubDsp && out.getSample(c, i) != 0.5f * in.getSample(c, i)) ++moved;
                if (same.getSample(c, i) != in.getSample(c, i)) ++exact0;   // contract: 0 is bit-exact (after the cut)
            }
        const bool lenOk = out.getNumSamples() == n && same.getNumSamples() == n && out.getNumChannels() == 2;
        ok = ok && r1 && r0 && lenOk && moved == 0 && exact0 == 0;
        detail << n << ":len=" << out.getNumSamples() << (kStubDsp ? " wrongTimeline=" + juce::String(moved) : juce::String()) << " notExact0="
               << exact0 << "  ";
    }
    int calls = 0;
    juce::AudioBuffer<float> big(2, 48000 * 5), o;
    big.clear();
    const bool stopped = !MrPlayer::shiftBuffer(big, o, 48000.0, 2, [&calls] { return ++calls > 3; });
    report("shiftBuffer: same length/timeline (delay cut, tail flushed), 0 = exact, cancel stops", ok && stopped,
           detail + "cancelled=" + juce::String((int) stopped) + " after " + juce::String(calls) + " checks");
}

static void testKeyShiftZeroIdentical()
{
    // shift 0 plays the files themselves: sample-identical to a player that never heard of key shift,
    // also after going +3 and back to 0 before anything was made
    const auto dir = freshTestDir("keyshift_zero");
    const double sr = 48000.0;
    const auto mrF = writeRampWav(dir.getChildFile("mr.wav"), sr, (int) (1.5 * sr), 997);
    const auto hF = writeRampWav(dir.getChildFile("h.wav"), sr, (int) (1.2 * sr), 613);
    auto run = [&](int mode) {
        MrPlayer p(false);
        p.setOutputRate(sr);
        if (mode == 1) p.setKeyShift(0);
        if (mode == 2) { p.setKeyShift(3); p.setKeyShift(0); }
        p.load(mrF, hF);
        p.service();
        p.play();
        std::vector<float> l, hl;
        readPlayer(p, l, hl, (int) (1.0 * sr));
        return std::make_pair(l, hl);
    };
    const auto a = run(0), b = run(1), c = run(2);
    const bool same = a == b && a == c;
    report("key shift 0 = the files themselves (sample-identical, MR and harmony track)", same,
           "identical(0)=" + juce::String((int) (a == b)) + " identical(+3 then 0)=" + juce::String((int) (a == c)));
    dir.deleteRecursively();
}

// a swap at sample sw (40 ms fade), against the same sound played whole in the old key (o) and in the new key
// (n) on the same timeline: the 40 ms level against what an equal-power fade of the two gives (each one's power
// weighted by cos^2 / sin^2), the largest sample step and the peak in the fade against the larger of the two
// keys' own there, and a click check: the step right at the fade's first and last sample against the largest
// step of the two keys within 200 ms around
struct SwapMetrics { double levelDb = 99.0, jump = 99.0, peak = 99.0, click = 99.0; };
static SwapMetrics swapMetrics(const std::vector<float>& x, const std::vector<float>& o, const std::vector<float>& n, int sw, double sr)
{
    SwapMetrics m;
    const int xf = (int) std::lround(0.040 * sr), around = (int) std::lround(0.200 * sr);
    if (sw - around < 1 || sw + xf + around > (int) juce::jmin(x.size(), o.size(), n.size())) return m;
    auto at = [](const std::vector<float>& v, int i) { return (double) v[(size_t) i]; };
    auto step = [&](const std::vector<float>& v, int i) { return std::abs(at(v, i) - at(v, i - 1)); };
    double pMix = 0.0, pWant = 0.0, pkMix = 0.0, pkRef = 0.0, jMix = 0.0, jRef = 0.0, jAround = 0.0;
    for (int i = sw; i < sw + xf; ++i) {
        const double th = juce::MathConstants<double>::halfPi * (double) (i - sw + 1) / (double) (xf + 1);
        pMix += at(x, i) * at(x, i);
        pWant += std::cos(th) * std::cos(th) * at(o, i) * at(o, i) + std::sin(th) * std::sin(th) * at(n, i) * at(n, i);
        pkMix = juce::jmax(pkMix, std::abs(at(x, i)));
        pkRef = juce::jmax(pkRef, std::abs(at(o, i)), std::abs(at(n, i)));
        if (i > sw) {
            jMix = juce::jmax(jMix, step(x, i));
            jRef = juce::jmax(jRef, step(o, i), step(n, i));
        }
    }
    for (int i = sw - around; i < sw + xf + around; ++i) jAround = juce::jmax(jAround, step(o, i), step(n, i));
    m.levelDb = 10.0 * std::log10(juce::jmax(1.0e-20, pMix) / juce::jmax(1.0e-20, pWant));
    m.jump = jMix / juce::jmax(1.0e-9, jRef);
    m.peak = pkMix / juce::jmax(1.0e-9, pkRef);
    m.click = juce::jmax(step(x, sw), step(x, sw + xf)) / juce::jmax(1.0e-9, jAround);
    return m;
}
static bool swapInRange(const SwapMetrics& m) { return std::abs(m.levelDb) <= 2.0 && m.jump <= 1.5 && m.peak <= 1.45 && m.click <= 1.5; }
static void testKeyShiftSwap()
{
    // playing at 0, then +2: the moved copy takes over at the same position (40 ms crossfade), the
    // harmony track with it, and the song still ends at its own length
    const auto dir = freshTestDir("keyshift_swap");
    const double sr = 48000.0;
    const int mrLen = (int) (3.0 * sr), hLen = (int) (2.5 * sr);
    const auto mrF = writeRampWav(dir.getChildFile("mr.wav"), sr, mrLen, 997);
    const auto hF = writeRampWav(dir.getChildFile("h.wav"), sr, hLen, 613);
    auto orig = [](int i, int period) { return 0.1f + (float) (i % period) / (float) (period * 3); };

    MrPlayer p(false);
    p.setOutputRate(sr);
    p.load(mrF, hF);
    p.service();
    p.play();
    std::vector<float> l1, h1, l2, h2;
    readPlayer(p, l1, h1, (int) (0.5 * sr));
    p.setKeyShift(2);
    readPlayer(p, l2, h2, (int) (4.0 * sr));   // past the end
    std::vector<float> l(l1), hl(h1);
    l.insert(l.end(), l2.begin(), l2.end());
    hl.insert(hl.end(), h2.begin(), h2.end());

    // which output samples are the original, which the moved copy, which in between
    const int fade = 480;   // 10 ms play fade-in at the start
    int before = 0, after = 0, between = 0, wrong = 0, firstMoved = -1, lastSound = -1;
    for (int i = 0; i < (int) l.size(); ++i) {
        if (l[(size_t) i] != 0.0f) lastSound = i;
        if (i < fade || i >= mrLen || !kStubDsp) continue;   // real core: the moved sound is not a simple formula
        const float o = orig(i, 997), v = l[(size_t) i];
        const float moved = 0.5f * o;
        const float tol = 4.0e-5f;   // the moved copy is kept as 16-bit (step 2/32767)
        if (firstMoved < 0 && v == o) ++before;
        else if (std::fabs(v - moved) < tol && (firstMoved >= 0 || between > 0)) { ++after; if (firstMoved < 0) firstMoved = i; }
        else if (firstMoved < 0 && v < o + tol && v > moved - tol) ++between;
        else ++wrong;
    }
    int hWrong = 0;
    if (kStubDsp)
        for (int i = (int) l.size() - 1; i >= firstMoved + 2048 && i >= 0; --i)
            if (i < hLen && std::fabs(hl[(size_t) i] - 0.5f * orig(i, 613)) > 4.0e-5f) ++hWrong;
    const int xfade = (int) std::lround(0.040 * sr);
    const bool lengthOk = lastSound == mrLen - 1 && std::abs(p.lengthSeconds() - 3.0) < 1.0e-9 && !p.isPlaying();
    // (the level check is the next test, against each key played alone)
    const bool ok = p.keyShiftPlaying() == 2 && !p.keyBusy() && wrong == 0 && hWrong == 0 && lengthOk
                    && (!kStubDsp || (between <= xfade && between >= xfade - 64 && firstMoved > (int) (0.5 * sr)));
    report("key change while playing: same position, 40 ms crossfade, harmony track too, same length", ok,
           "playing=" + juce::String(p.keyShiftPlaying()) + " original=" + juce::String(before) + " crossfade=" + juce::String(between)
               + " (want " + juce::String(xfade) + ") moved=" + juce::String(after) + " from sample " + juce::String(firstMoved)
               + " (asked at " + juce::String((int) (0.5 * sr)) + ", ring ahead) wrong=" + juce::String(wrong) + " harmonyWrong="
               + juce::String(hWrong) + " lastSound=" + juce::String(lastSound) + " (want " + juce::String(mrLen - 1) + ")"
               + (kStubDsp ? "" : " [real core: content not compared]"));
    dir.deleteRecursively();
}

static void testKeyShiftSwapLevel()
{
    // fixed equal-power swap, against each key played alone: 40 ms level within +-2 dB of what an equal-power
    // fade of the two gives, sample step <= 1.5x and peak <= 1.45x of the two keys' own (an equal-power sum
    // reaches up to sqrt 2 of both), no click at the fade's ends (<= 1.5x the steps around).
    // Sounds: a held note, an odd-harmonic tone (like the selftest mr.wav), and a music-like file when
    // SINGMODE_QC_MUSIC names one; shifts +2, -5, +6; three swap points each
    const auto dir = freshTestDir("keyshift_level");
    const double sr = 48000.0;
    const int len = (int) (4.0 * sr);
    std::vector<float> note((size_t) len), odd((size_t) len);
    std::mt19937 rng(11);
    std::normal_distribution<float> nd(0.0f, 0.02f);
    for (int i = 0; i < len; ++i) {
        const double t = (double) i / sr;
        note[(size_t) i] = (float) (0.25 * std::sin(2 * kPi * 250 * t) + 0.12 * std::sin(2 * kPi * 500 * t + 0.7)
                                    + 0.06 * std::sin(2 * kPi * 750 * t + 1.9)) + nd(rng);
        odd[(size_t) i] = (float) (0.4 * (std::sin(2 * kPi * 440 * t) + std::sin(2 * kPi * 1320 * t) / 3 + std::sin(2 * kPi * 2200 * t) / 5
                                          + std::sin(2 * kPi * 3080 * t) / 7));
    }
    std::vector<std::pair<juce::String, juce::File>> sounds { { "held note", writeWav(dir.getChildFile("note.wav"), sr, note) },
                                                              { "odd harmonics", writeWav(dir.getChildFile("odd.wav"), sr, odd) } };
    const auto music = juce::SystemStats::getEnvironmentVariable("SINGMODE_QC_MUSIC", {});
    if (music.isNotEmpty() && juce::File(music).existsAsFile()) sounds.push_back({ "music-like", juce::File(music) });

    // the whole sound in one key from the start (the moved copy is made while stopped, so it starts at 0)
    auto alone = [&](const juce::File& file, int shift) {
        MrPlayer p(false);
        p.setOutputRate(sr);
        p.setKeyShift(shift);
        p.load(file);
        p.service();
        for (int k = 0; k < 20000 && p.keyBusy(); ++k) { p.service(); juce::Thread::sleep(1); }
        p.play();
        std::vector<float> l, hl;
        readPlayer(p, l, hl, (int) std::lround(p.lengthSeconds() * sr));
        return l;
    };
    juce::String detail;
    bool ok = true;
    int runs = 0, fails = 0;
    for (const auto& [name, file] : sounds) {
        const auto old = alone(file, 0);
        double worstLevel = 0.0, worstJump = 0.0, worstPeak = 0.0, worstClick = 0.0;
        juce::String each;
        for (const int shift : { 2, -5, 6 }) {
            const auto moved = alone(file, shift);
            for (const double pressAt : { 0.6, 1.1, 1.7 }) {
                MrPlayer p(false);
                p.setOutputRate(sr);
                p.load(file);
                p.service();
                p.play();
                std::vector<float> l1, h1, l2, h2;
                readPlayer(p, l1, h1, (int) (pressAt * sr));
                p.setKeyShift(shift);
                readPlayer(p, l2, h2, (int) ((p.lengthSeconds() - pressAt) * sr));
                l1.insert(l1.end(), l2.begin(), l2.end());
                const auto m = swapMetrics(l1, old, moved, (int) std::lround(p.keyHeardAtSeconds() * sr), sr);
                const bool good = p.keyShiftHeard() == shift && swapInRange(m);
                ++runs;
                each << " [" << (shift > 0 ? "+" : "") << shift << "@" << juce::String(p.keyHeardAtSeconds(), 2) << "s " << juce::String(m.levelDb, 2)
                     << " dB " << juce::String(m.jump, 2) << " " << juce::String(m.peak, 2) << " " << juce::String(m.click, 2) << (good ? "" : " MISS") << "]";
                if (!good) ++fails;
                ok = ok && good;
                if (std::abs(m.levelDb) > std::abs(worstLevel)) worstLevel = m.levelDb;
                worstJump = juce::jmax(worstJump, m.jump);
                worstPeak = juce::jmax(worstPeak, m.peak);
                worstClick = juce::jmax(worstClick, m.click);
            }
        }
        detail << "\n    " << name << ": worst level " << juce::String(worstLevel, 2) << " dB, step " << juce::String(worstJump, 3) << ", peak "
               << juce::String(worstPeak, 3) << ", click " << juce::String(worstClick, 3) << " |" << each;
    }
    detail << "\n    (" << runs - fails << "/" << runs << " swaps in range; each [shift@time level step peak click])";
    report("key swap (fixed equal power) vs each key alone: level +-2 dB, step <= 1.5x, peak <= 1.45x, click <= 1.5x", ok, detail);
    dir.deleteRecursively();
}
static void testKeyShiftCancel()
{
    const auto dir = freshTestDir("keyshift_cancel");
    const double sr = 48000.0;
    const auto mrF = writeRampWav(dir.getChildFile("mr.wav"), sr, (int) (120.0 * sr), 997);
    const auto hF = writeRampWav(dir.getChildFile("h.wav"), sr, (int) (120.0 * sr), 613);
    {   // offline: four presses before anything runs -> one copy, the last value
        MrPlayer p(false);
        p.setOutputRate(sr);
        p.load(mrF, hF);
        p.service();
        for (int v = 1; v <= 4; ++v) p.setKeyShift(v);
        p.service();
        report("rapid key presses (offline): only the last value is made", p.keyShiftPlaying() == 4 && p.keyRendersFinished() == 1,
               "playing=" + juce::String(p.keyShiftPlaying()) + " made=" + juce::String(p.keyRendersFinished()));
    }
    {   // threads: a running render is cancelled by the next press; the last value wins
        MrPlayer p(true);
        p.setOutputRate(sr);
        p.load(mrF, hF);
        for (int k = 0; k < 200 && !p.isLoaded(); ++k) juce::Thread::sleep(5);
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        for (int v = 1; v <= 5; ++v) {
            p.setKeyShift(v);
            juce::Thread::sleep(2);
        }
        const bool busySeen = p.keyBusy();
        while (p.keyBusy() && juce::Time::getMillisecondCounterHiRes() - t0 < 60000.0) juce::Thread::sleep(10);
        const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
        report("rapid key presses (threads): earlier work cancelled, the last value plays",
               p.keyShiftPlaying() == 5 && !p.keyBusy() && p.keyRendersFinished() < 5 && busySeen,
               "playing=" + juce::String(p.keyShiftPlaying()) + " made=" + juce::String(p.keyRendersFinished()) + " of 5 asked, busy at first="
                   + juce::String((int) busySeen) + " done after " + juce::String(ms, 0) + " ms (2 x 120 s tracks)");
    }
    dir.deleteRecursively();
}

static void testKeyShiftRefusesLong()
{
    // over the memory limit: refused (plays in its own key), nothing is made; checked with a header-only
    // length so the test does not need a 10-minute file: a WAV of 601 s of silence at 8 kHz mono
    const auto dir = freshTestDir("keyshift_long");
    const auto f = dir.getChildFile("long.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
        auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}.withSampleRate(8000).withNumChannels(1).withBitsPerSample(16));
        juce::AudioBuffer<float> b(1, 8000);
        b.clear();
        for (int s = 0; s < 601 && w; ++s) w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
    }
    MrPlayer p(false);
    p.setOutputRate(48000.0);
    p.setKeyShift(2);
    p.load(f);
    p.service();
    report("key shift on a file over 10 min: refused, plays in its own key", p.keyRefused() && p.keyShiftPlaying() == 0 && !p.keyBusy()
                                                                                 && p.keyRendersFinished() == 0,
           "refused=" + juce::String((int) p.keyRefused()) + " playing=" + juce::String(p.keyShiftPlaying()) + " busy=" + juce::String((int) p.keyBusy()));
    dir.deleteRecursively();
}

static void testKeyShiftController()
{
    Controller ctl(false, juce::File());
    auto& lib = ctl.songs();
    const auto dir = freshTestDir("keyshift_ctl");
    auto& a = lib.add(writeRampWav(dir.getChildFile("a.wav"), 48000.0, 4800, 97));
    a.key = 5;   // F major
    auto& b = lib.add(writeRampWav(dir.getChildFile("b.wav"), 48000.0, 4800, 97));
    b.key = 2;
    b.scale = singdsp::Scale::Chromatic;
    const auto ida = lib.songs[0].id, idb = lib.songs[1].id;
    ctl.selectSong(ida);
    auto& s = ctl.settings();
    s.tune.key = 9;   // picked by hand in the auto-tune window: the song's key wins on the next change
    ctl.setSongKeyShift(ida, 9);
    const bool up = lib.find(ida)->keyShift == 6 && s.tune.key == 11 && ctl.engine().mr().keyShiftWanted() == 6;
    ctl.setSongKeyShift(ida, -10);
    const bool down = lib.find(ida)->keyShift == -6 && s.tune.key == 11 && ctl.engine().mr().keyShiftWanted() == -6;
    ctl.setSongKeyShift(ida, -3);
    const bool minus3 = s.tune.key == 2 && s.tune.noteEnabled[2] && s.tune.noteEnabled[7] && !s.tune.noteEnabled[3];
    ctl.selectSong(idb);
    ctl.setSongKeyShift(idb, 4);
    const bool chrom = s.tune.key == 2 && ctl.engine().mr().keyShiftWanted() == 4;
    ctl.selectSong(ida);   // back: "지금 곡으로" uses the moved key, the player the saved shift
    const bool reselect = s.tune.key == 2 && ctl.engine().mr().keyShiftWanted() == -3;
    ctl.openMr(dir.getChildFile("a.wav"));   // a file on its own: no key setting
    const bool single = ctl.engine().mr().keyShiftWanted() == 0;
    report("controller: clamp -6..6, auto-tune/harmony key follows (song key wins), chromatic moves files only",
           up && down && minus3 && chrom && reselect && single,
           "+9->6 key " + juce::String((int) up) + ", -10->-6 " + juce::String((int) down) + ", -3 -> D major " + juce::String((int) minus3)
               + ", chromatic " + juce::String((int) chrom) + ", reselect " + juce::String((int) reselect) + ", single file 0 " + juce::String((int) single));
    dir.deleteRecursively();
}

static void testKeyShiftRecording()
{
    // 반주.wav / 믹스.wav carry the moved sound: same voice input, one rig at 0 and one at +2
    auto record = [](int shift, const char* name) {
        RecRig rig;
        rig.e.mr().setKeyShift(shift);
        rig.e.mr().load(rig.mrFile);
        rig.e.mr().service();
        rig.e.mr().play();
        const auto base = freshTestDir(name);
        Recorder rec(rig.e.recordTap());
        rec.start(base, K("키 조절"), true, rig.sr);
        rig.processed = 0;
        rig.run(1.0);
        rec.stop();
        const auto d = onlySubfolder(base);
        return std::make_tuple(readWavFile(d.getChildFile(K("반주.wav"))), readWavFile(d.getChildFile(K("믹스.wav"))),
                               readWavFile(d.getChildFile(K("목소리.wav"))), rig.e.mr().keyShiftPlaying());
    };
    const auto [back0, mix0, voice0, k0] = record(0, "keyshift_rec0");
    const auto [back2, mix2, voice2, k2] = record(2, "keyshift_rec2");
    juce::ignoreUnused(mix0, voice0);
    const bool files = back0.ok && back2.ok && mix2.ok && voice2.ok && back0.length == back2.length && back2.length == mix2.length;
    double backErr = 0.0, mixErr = 0.0, backPeak = 0.0;
    if (files)
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < (int) back2.length; ++i) {
                const double moved = kStubDsp ? 0.5 * back0.buf.getSample(c, i) : back2.buf.getSample(c, i);
                backErr = juce::jmax(backErr, std::abs((double) back2.buf.getSample(c, i) - moved));
                mixErr = juce::jmax(mixErr, (double) std::abs(mix2.buf.getSample(c, i) - (voice2.buf.getSample(c, i) + back2.buf.getSample(c, i))));
                backPeak = juce::jmax(backPeak, (double) std::abs(back2.buf.getSample(c, i)));
            }
    const bool ok = files && k0 == 0 && k2 == 2 && backErr < 2.0e-5 && mixErr < 1.0e-5 && backPeak > 0.05;   // 16-bit copy x MR 50 %
    report("recording with a key shift: 반주.wav is the moved MR, 믹스.wav = 목소리 + moved 반주", ok,
           "keyShift 0/2 playing=" + juce::String(k0) + "/" + juce::String(k2) + " lengths=" + juce::String(back2.length) + "/" + juce::String(mix2.length)
               + " back vs moved max=" + juce::String(backErr, 9) + " mix residual=" + juce::String(mixErr, 9) + " backPeak=" + juce::String(backPeak, 3)
               + (kStubDsp ? " (stub: moved = x0.5)" : " [real core: moved content not compared]"));
}

// the auto-tune key waits for the moved MR to come out while playing; at once when stopped
static void testKeyFollowsHeard()
{
    const auto dir = freshTestDir("keyshift_follow");
    const double sr = 48000.0;
    Controller ctl(false, juce::File());
    auto& lib = ctl.songs();
    lib.add(writeRampWav(dir.getChildFile("a.wav"), sr, (int) (60.0 * sr), 997)).key = 5;   // F major (long enough for every part below)
    const auto id = lib.songs[0].id;
    ctl.selectSong(id);
    auto& mr = ctl.engine().mr();
    auto& s = ctl.settings();
    for (int k = 0; k < 400 && !mr.isLoaded(); ++k) juce::Thread::sleep(5);
    mr.play();
    std::vector<float> l(1024), r(1024);
    // one "audio block" + one controller tick; reads a little faster than real time
    struct Step { int key, heard, applied; };
    auto tick = [&](std::vector<Step>* log) {
        mr.read(l.data(), r.data(), (int) l.size());
        ctl.followHeardKey();
        if (log) log->push_back({ s.tune.key, mr.keyShiftHeard(), mr.keyShiftPlaying() });
        juce::Thread::sleep(2);
    };
    for (int k = 0; k < 50; ++k) tick(nullptr);

    {   // one press while playing
        std::vector<Step> log;
        ctl.setSongKeyShift(id, 2);
        const bool keptAtPress = s.tune.key == 5;
        for (int k = 0; k < 3000 && mr.keyShiftHeard() != 2; ++k) tick(&log);
        tick(&log);
        int early = 0, waitedSwapped = 0, late = 0;
        for (const auto& st : log) {
            if (st.heard != 2 && st.key != 5) ++early;                 // changed before the moved sound came out
            if (st.heard != 2 && st.applied == 2 && st.key == 5) ++waitedSwapped;   // swapped, still queued: old key kept
            if (st.heard == 2 && st.key != 7) ++late;
        }
        report("playing: auto-tune key stays until the moved MR comes out, then follows (F -> G)",
               keptAtPress && early == 0 && late == 0 && waitedSwapped > 0 && s.tune.key == 7 && ctl.tunedKeyShift() == 2,
               "kept at press=" + juce::String((int) keptAtPress) + " ticks before heard=" + juce::String((int) log.size())
                   + " (swapped but still queued, old key: " + juce::String(waitedSwapped) + ") early=" + juce::String(early)
                   + " late=" + juce::String(late) + " key now=" + juce::String(s.tune.key));
    }
    {   // five quick presses while playing: no key in between
        std::vector<Step> log;
        for (int v = 3; v <= 6; ++v) { ctl.setSongKeyShift(id, v); juce::Thread::sleep(1); }
        ctl.setSongKeyShift(id, -1);
        for (int k = 0; k < 3000 && mr.keyShiftHeard() != -1; ++k) tick(&log);
        tick(&log);
        juce::Array<int> keys, heard;
        for (const auto& st : log) { keys.addIfNotAlreadyThere(st.key); heard.addIfNotAlreadyThere(st.heard); }
        juce::String seq;
        for (int k : keys) seq << k << " ";
        report("playing: 5 quick presses -> the auto-tune key goes G -> E only (no value in between)",
               keys == juce::Array<int> { 7, 4 } && heard == juce::Array<int> { 2, -1 },
               "keys seen: " + seq + "heard shifts: " + juce::String(heard.size()) + " made=" + juce::String(mr.keyRendersFinished()));
    }
    {   // stopped: at once, and the next play starts in the new key
        mr.pause();
        for (int k = 0; k < 20; ++k) tick(nullptr);
        ctl.setSongKeyShift(id, 4);
        const bool atOnce = s.tune.key == 9;
        // waits on the state, not on time: keyBusy() turns false only once the queue has been refilled in the
        // new key (MrPlayer publishes the applied key last). `heard` below comes from the chunks actually read,
        // so any old-key chunk that came out after play would show here
        int waited = 0;
        for (; waited < 7500 && mr.keyBusy(); ++waited) juce::Thread::sleep(2);
        const bool readyBeforePlay = !mr.keyBusy();
        mr.play();
        std::vector<Step> log;
        for (int k = 0; k < 30; ++k) tick(&log);
        int other = 0;
        juce::String firstOther;
        for (size_t k = 0; k < log.size(); ++k)
            if (log[k].key != 9 || log[k].heard != 4) {
                if (other++ < 4)
                    firstOther << " [tick " << (int) k << ": key " << log[k].key << " heard " << log[k].heard << " applied " << log[k].applied << "]";
            }
        report("stopped: the auto-tune key follows at once (A), the next play is already in the new key",
               atOnce && readyBeforePlay && other == 0,
               "atOnce=" + juce::String((int) atOnce) + " ready before play=" + juce::String((int) readyBeforePlay) + " (waited "
                   + juce::String(waited * 2) + " ms) ticks not in the new key after play=" + juce::String(other) + firstOther);
    }
    {   // stopped, key pressed, play pressed before the moved copy is ready: starts in the old key (sound and
        // auto-tune), then swaps like a change while playing (crossfade, auto-tune with the moved sound)
        // from the top and at about real time (the ticks above read ~10x faster than real time, so a slow
        // copy under load could otherwise run into the song's end before the swap)
        mr.pause();
        for (int k = 0; k < 20; ++k) tick(nullptr);
        mr.seekSeconds(0.0);
        for (int k = 0; k < 20; ++k) tick(nullptr);
        auto slowTick = [&](std::vector<Step>* lg) { tick(lg); juce::Thread::sleep(18); };   // 1024 frames ~ 21 ms
        ctl.setSongKeyShift(id, 1);
        const bool pausedAtOnce = s.tune.key == 6;   // stopped: follows at once (nothing is heard)
        const bool stillRendering = mr.keyBusy();
        mr.play();
        std::vector<Step> log;
        slowTick(&log);
        const double playFrom = mr.positionSeconds();
        for (int k = 0; k < 3000 && mr.keyShiftHeard() != 1; ++k) slowTick(&log);
        slowTick(&log);
        int oldPart = 0, wrong = 0;
        bool movedSeen = false;
        for (const auto& st : log) {
            if (st.heard == 4 && !movedSeen) { ++oldPart; if (st.key != 9) ++wrong; }
            else if (st.heard == 1) { movedSeen = true; if (st.key != 6) ++wrong; }   // followed in the same tick
            else ++wrong;   // any other heard value, or the old key again after the moved one
        }
        const double swapAt = mr.keyHeardAtSeconds();
        report("play pressed while the copy is being made: old key first (sound and auto-tune), then a crossfade swap",
               pausedAtOnce && stillRendering && oldPart > 0 && movedSeen && wrong == 0 && swapAt > playFrom,
               "stopped follows at once=" + juce::String((int) pausedAtOnce) + " rendering at play=" + juce::String((int) stillRendering)
                   + " ticks in the old key after play=" + juce::String(oldPart) + " moved heard=" + juce::String((int) movedSeen)
                   + " wrong ticks=" + juce::String(wrong) + " swap at " + juce::String(swapAt, 3) + " s (play from " + juce::String(playFrom, 3) + " s)");
    }
    mr.stop();
    dir.deleteRecursively();
}

// every text of the 키 조절 line, in both windows: width <= its box (and the stepper values)
static void testKeyTextsFit()
{
    juce::ScopedJuceInitialiser_GUI gui;
    Controller ctl(false, juce::File());
    ctl.songs().add(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_fit.wav")).key = 5;
    ctl.settings().currentSongId = ctl.songs().songs[0].id;
    ui::SongsView songs(ctl);
    songs.setSize(songs.preferredSize().x, songs.preferredSize().y);
    ui::MainView main(ctl);
    main.setSize(main.preferredSize().x, main.preferredSize().y);
    const auto fStatus = theme::font(ui::kKeyStatusPx), fValue = theme::font(ui::kKeyValuePx);
    const auto texts = ui::keyShiftStatusTexts();
    struct Widest { juce::String text; float w = 0.0f; } busy, refused, result, value;
    for (const auto& t : texts) {
        const float w = theme::textWidth(t, fStatus);
        auto& slot = t == texts[0] ? busy : t == texts[1] ? refused : result;
        if (w > slot.w) slot = { t, w };
    }
    for (int sh = Song::kMinKeyShift; sh <= Song::kMaxKeyShift; ++sh) {
        const auto t = ui::keyShiftText(sh);
        const float w = theme::textWidth(t, fValue);
        if (w > value.w) value = { t, w };
    }
    const int songsW = songs.keyStatusBounds().getWidth(), mainW = main.keyStatusBounds().getWidth();
    const int valueW = juce::jmin(songs.keyValueBounds().getWidth(), main.keyValueBounds().getWidth());
    const float widest = juce::jmax(busy.w, refused.w, result.w);
    const bool ok = widest <= (float) juce::jmin(songsW, mainW) && value.w <= (float) valueW && songsW > 0 && mainW > 0;
    auto row = [](const Widest& x) { return "'" + x.text + "' " + juce::String(x.w, 1) + " px"; };
    report("키 조절 texts fit: every status x both windows, every value", ok,
           juce::String(texts.size()) + " texts; widest: busy " + row(busy) + ", too long " + row(refused) + ", result " + row(result)
               + " | box: 곡 준비 " + juce::String(songsW) + " px, 메인 " + juce::String(mainW) + " px | value " + row(value) + " in "
               + juce::String(valueW) + " px | main window height " + juce::String(main.getHeight()));
}

// the 키 조절 value ("0", "+2", "−6") between its [−] and [+]: the drawn ink, found in a rendering of the value,
// is as far from either button (within 1 px) and at least 8 px from both, and its vertical middle is the
// buttons' (within 1 px), for every value, in both windows
static void testKeyValueGaps()
{
    juce::ScopedJuceInitialiser_GUI gui;
    Controller ctl(false, juce::File());
    ctl.songs().add(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_gap.wav")).key = 5;
    ctl.settings().currentSongId = ctl.songs().songs[0].id;
    ui::SongsView songs(ctl);
    songs.setSize(songs.preferredSize().x, songs.preferredSize().y);
    ui::MainView main(ctl);
    main.setSize(main.preferredSize().x, main.preferredSize().y);
    bool ok = true;
    int minGap = 999, worstDiff = 0;
    double worstV = 0.0;
    juce::String detail;
    auto measure = [&](const char* where, ui::KeyStepper& st) {
        detail << where << ":";
        for (int sh = Song::kMinKeyShift; sh <= Song::kMaxKeyShift; ++sh) {
            st.set(sh, true);
            const auto img = st.value.createComponentSnapshot(st.value.getLocalBounds(), false, 1.0f);
            int inkL = -1, inkR = -1, inkT = -1, inkB = -1;
            for (int x = 0; x < img.getWidth(); ++x)
                for (int y = 0; y < img.getHeight(); ++y)
                    if (img.getPixelAt(x, y).getAlpha() > 40) {
                        if (inkL < 0) inkL = x;
                        inkR = x;
                        inkT = inkT < 0 ? y : juce::jmin(inkT, y);
                        inkB = juce::jmax(inkB, y);
                    }
            const int gl = st.value.getX() + inkL - st.minus.getRight();
            const int gr = st.plus.getX() - (st.value.getX() + inkR + 1);
            const double inkMid = st.value.getY() + (inkT + inkB + 1) * 0.5;
            const double vOff = inkMid - st.minus.getBounds().toDouble().getCentreY();
            worstV = std::abs(vOff) > std::abs(worstV) ? vOff : worstV;
            const bool good = inkL >= 0 && std::abs(gl - gr) <= 1 && juce::jmin(gl, gr) >= 8 && std::abs(vOff) <= 1.0;
            ok = ok && good;
            minGap = juce::jmin(minGap, gl, gr);
            worstDiff = juce::jmax(worstDiff, std::abs(gl - gr));
            // every value (the report wants the whole table)
                detail << " '" << ui::keyShiftText(sh) << "' " << gl << "/" << gr << " px v" << juce::String(vOff, 1) << (good ? "" : " MISS");
        }
        detail << "  ";
    };
    measure("곡 준비", songs.keyStepper());
    measure("메인", main.keyStepper());
    report("키 조절 value: ink centred between [−] and [+] (left/right within 1 px, >= 8 px, vertical within 1 px), every value, both windows", ok,
           detail + "| smallest gap " + juce::String(minGap) + " px, largest left/right difference " + juce::String(worstDiff)
               + " px, largest vertical offset " + juce::String(worstV, 1) + " px");
}

// SingModeTests --key-memory: 10 min MR + 10 min harmony track (48 kHz stereo), moved twice in a row and then
// pressed five times quickly: peak committed memory of this process (target <= 700 MB)
static int keyMemory()
{
    const auto dir = freshTestDir("keyshift_memory");
    const double sr = 48000.0;
    const int secs = 599;   // just under the limit
    auto writeLong = [&](const juce::String& name, double hz) {
        const auto f = dir.getChildFile(name);
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
        auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}.withSampleRate(sr).withNumChannels(2).withBitsPerSample(16));
        juce::AudioBuffer<float> b(2, (int) sr);
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> u(-0.05f, 0.05f);
        for (int s = 0; s < secs && w; ++s) {
            for (int i = 0; i < b.getNumSamples(); ++i) {
                const float v = 0.3f * (float) std::sin(2.0 * kPi * hz * (double) (s * (int) sr + i) / sr) + u(rng);
                b.setSample(0, i, v);
                b.setSample(1, i, v * 0.8f);
            }
            w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
        }
        return f;
    };
    const auto mrF = writeLong("mr.wav", 220.0), hF = writeLong("h.wav", 330.0);
    auto mem = [] { return win::processMemory(); };
    const auto base = mem();
    double t0 = juce::Time::getMillisecondCounterHiRes();
    auto waitIdle = [](MrPlayer& p) {
        for (int k = 0; k < 60000 && p.keyBusy(); ++k) juce::Thread::sleep(10);
    };
    juce::String log;
    {
        MrPlayer p(true);
        p.setOutputRate(sr);
        p.load(mrF, hF);
        for (int k = 0; k < 400 && !p.isLoaded(); ++k) juce::Thread::sleep(5);
        p.setKeyShift(2);
        waitIdle(p);
        const double first = (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
        log << "+2 made in " << juce::String(first, 1) << " s, private " << juce::String(mem().privateMB, 0) << " MB; ";
        t0 = juce::Time::getMillisecondCounterHiRes();
        p.setKeyShift(3);   // the +2 copies still play while +3 is made
        waitIdle(p);
        log << "+3 made in " << juce::String((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 1) << " s, private "
            << juce::String(mem().privateMB, 0) << " MB; ";
        for (int v = 4; v <= 8; ++v) { p.setKeyShift(v > 6 ? 6 - v : v); juce::Thread::sleep(30); }   // 4 5 6 -1 -2
        waitIdle(p);
        log << "5 quick presses -> " << p.keyShiftPlaying() << ", private " << juce::String(mem().privateMB, 0) << " MB (made "
            << p.keyRendersFinished() << " in all); ";
    }
    const auto end = mem();
    const bool ok = end.peakPrivateMB <= 700.0;
    report("key shift memory: 10 min MR + 10 min harmony track, peak committed memory <= 700 MB", ok,
           log + "base " + juce::String(base.privateMB, 0) + " MB, peak " + juce::String(end.peakPrivateMB, 0) + " MB (working set peak "
               + juce::String(end.peakWorkingSetMB, 0) + " MB), after the player is gone " + juce::String(end.privateMB, 0) + " MB");
    dir.deleteRecursively();
    return failures == 0 ? 0 : 1;
}


// ------------------------------------------------------------------ 목소리 톤 (phase 5)
static AppSettings toneSettings(float tilt)
{
    AppSettings s;
    s.toneTilt = tilt;   // the handle is added when the engine applies the settings
    return s;
}

static void testToneSettings()
{
    // an older settings file (no "tone" entry): defaults, which change nothing
    AppSettings a;
    auto v = a.toVar();
    v.getDynamicObject()->removeProperty("tone");
    const auto old = AppSettings::fromVar(v);
    const bool oldOk = old.tone.isNeutral() && old.toneTilt == 0.0f && !old.tone.bypass && old.tone.autoLevel
                       && old.tone.bands[0].on == false && old == AppSettings();
    // round trip of every field
    AppSettings b;
    b.tone.bypass = true;
    b.tone.autoLevel = false;
    b.tone.lowCutSlope = 24;
    b.toneTilt = -3.5f;
    for (int i = 0; i < singdsp::ToneParams::kBands; ++i) {
        auto& band = b.tone.bands[(size_t) i];
        band.on = i % 2 == 0;
        band.freqHz = 50.0f + 37.0f * (float) i;
        band.gainDb = i == 0 ? 0.0f : -5.5f + 2.2f * (float) i;
        band.q = 0.4f + 0.3f * (float) i;
    }
    b.tone.clamp();
    const auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_test_tone.json");
    b.saveTo(f);
    bool loaded = false;
    const auto c = AppSettings::loadFrom(f, &loaded);
    f.deleteFile();
    const bool trip = loaded && c == b && !(c == AppSettings());
    // out-of-range / broken values come back clamped
    auto w = b.toVar();
    auto* bands = w["tone"]["bands"].getArray();
    bands->getReference(2).getDynamicObject()->setProperty("gain", 40.0);
    bands->getReference(3).getDynamicObject()->setProperty("freq", 5.0);
    bands->getReference(4).getDynamicObject()->setProperty("q", 99.0);
    const auto d = AppSettings::fromVar(w);
    const bool clamped = d.tone.bands[2].gainDb == 12.0f && d.tone.bands[3].freqHz == 20.0f && d.tone.bands[4].q == 8.0f;
    report("목소리 톤 settings: old file = defaults (no change), round trip, bad values clamped", oldOk && trip && clamped,
           "old file neutral=" + juce::String((int) oldOk) + " round trip=" + juce::String((int) trip) + " clamped=" + juce::String((int) clamped));
}

static void testToneTiltMapping()
{
    // the handle dragged slowly from 0 to 10 (as the slider sends it), then back to 0 in 0.1 steps:
    // the applied gains must be the mapping itself (no 0.1 dB rounding adding up), and 0 again at 0
    juce::ScopedJuceInitialiser_GUI gui;
    const float want[6] = { 0.0f, -1.5f, -2.0f, 0.0f, 4.0f, 4.5f };
    struct Way { const char* name; double step; };
    const Way ways[] = { { "0.05 x 200", 0.05 }, { "0.1 x 100", 0.1 }, { "0.3 x 34", 0.3 } };
    bool ok = true;
    for (const auto& w : ways) {
        Controller ctl(false, juce::File());
        ctl.settings().tone.bands[3].gainDb = 2.5f;   // one band set by hand in 자세히: it stays
        double pos = 0.0;
        while (pos < 10.0) {
            pos = juce::jmin(10.0, pos + w.step);
            ctl.setToneTilt((float) pos);
        }
        auto t = ctl.appliedTone();
        double worst = 0.0;
        for (int b = 1; b < 6; ++b)
            worst = juce::jmax(worst, std::fabs((double) t.bands[(size_t) b].gainDb - (want[b] + (b == 3 ? 2.5 : 0.0))));
        // back to 0 in 0.1 steps from where the slider is (floating point, as a slider does it)
        double back = ctl.settings().toneTilt;
        while (back > 0.05) {   // the last step lands at (almost) 0, as on a slider
            back -= 0.1;
            ctl.setToneTilt((float) back);
        }
        t = ctl.appliedTone();
        bool zero = ctl.settings().toneTilt == 0.0f && t.bands[3].gainDb == 2.5f;
        for (int b = 1; b < 6; ++b) zero = zero && (b == 3 || t.bands[(size_t) b].gainDb == 0.0f);
        // with the hand-set band back at 0 too, the EQ is neutral (bit-exact pass-through)
        ctl.settings().tone.bands[3].gainDb = 0.0f;
        const bool neutral = ctl.appliedTone().isNeutral();
        ok = ok && worst <= 0.05 && zero && neutral;
        std::printf("    drag %-11s up to 10: worst |gain - mapping| %.4f dB; back to 0 in 0.1 steps: handle %g, bands exactly 0 %d, neutral %d\n",
                    w.name, worst, (double) ctl.settings().toneTilt, (int) zero, (int) neutral);
    }
    // the ends
    const auto hi = effectiveTone({}, 10.0f), lo = effectiveTone({}, -10.0f);
    const bool ends = hi.bands[1].gainDb == -1.5f && hi.bands[2].gainDb == -2.0f && hi.bands[3].gainDb == 0.0f && hi.bands[4].gainDb == 4.0f
                      && hi.bands[5].gainDb == 4.5f && lo.bands[1].gainDb == 3.5f && lo.bands[2].gainDb == 4.0f && lo.bands[4].gainDb == -1.5f
                      && lo.bands[5].gainDb == -2.0f && effectiveTone({}, 0.0f).isNeutral();
    report("목소리 톤 handle dragged 0 -> 10 (0.05 / 0.1 / 0.3 steps) = {-1.5,-2,0,+4,+4.5} within 0.05 dB, back to 0 = exactly 0, ends",
           ok && ends, "see the lines above; ends=" + juce::String((int) ends));
}

// neutral tone = the voice is not touched: after moving the tone and moving it back, the output is the same,
// sample for sample, as an engine whose tone never moved (both modes)
static void testToneNeutralExact()
{
    juce::String detail;
    bool ok = true;
    for (int mi = 0; mi < 2; ++mi) {
        const Mode m = mi == 0 ? Mode::Talk : Mode::Sing;
        VcRig a(m), c(m);
        a.vowelHz = c.vowelHz = 146.83;
        c.s = toneSettings(8.0f);
        c.s.reverb = 0.0f;
        c.s.gateThresholdDb = -90.0f;
        c.s.tune = a.s.tune;
        c.s.tone.bands[0].on = true;
        c.apply();
        c.run(0.5);
        c.s.tone = singdsp::ToneParams();
        c.s.toneTilt = 0.0f;
        c.apply();
        c.run(0.5);
        a.run(0.5);
        a.run(0.5);
        std::vector<float> ar, cr;
        const auto x = a.run(0.5, &ar), z = c.run(0.5, &cr);
        double maxErr = 0.0;
        for (size_t i = 0; i < x.size(); ++i)
            maxErr = juce::jmax(maxErr, std::fabs((double) x[i] - z[i]), std::fabs((double) ar[i] - cr[i]));
        ok = ok && maxErr == 0.0;
        detail << (mi == 0 ? "talk" : "sing") << " max diff " << juce::String(maxErr, 9) << "; ";
    }
    report("목소리 톤 at 0 dB (after being moved and moved back) = the same output as never moved (talk, sing)", ok, detail);
}

// the tone does not add delay: output with the tone on lines up with the output without it (lag 0), both modes;
// and it really changes the sound (the presence band raises 4 kHz)
static void testToneNoDelay()
{
    juce::String detail;
    bool ok = true;
    for (int mi = 0; mi < 2; ++mi) {
        const Mode m = mi == 0 ? Mode::Talk : Mode::Sing;
        VcRig a(m), c(m);
        a.vowelHz = c.vowelHz = 146.83;
        c.s.tone.bands[2].gainDb = 6.0f;   // 300 Hz +6
        c.s.tone.autoLevel = false;
        c.apply();
        a.run(0.5);
        c.run(0.5);
        const auto x = a.run(1.0), z = c.run(1.0);
        const int lag = bestLagOf(x.data(), z.data(), 4800, 24000, 200);
        const double ratio = 20.0 * std::log10(rmsOf(z.data() + 4800, 24000) / juce::jmax(1.0e-9, rmsOf(x.data() + 4800, 24000)));
        const bool good = lag == 0 && ratio > 1.0;
        ok = ok && good;
        detail << (mi == 0 ? "talk" : "sing") << ": best lag " << lag << " samples, level " << juce::String(ratio, 2) << " dB; ";
    }
    report("목소리 톤 adds no delay (cross-correlation peak at lag 0, talk and sing) and is heard", ok, detail);
}

// switching talk <-> sing with a strong tone on: no bigger sample step than the plain crossfade without tone
static void testToneModeSwitch()
{
    auto run = [](bool tone) {
        const double sr = 48000.0;
        const int block = 128;
        SingEngine e(false);
        AppSettings s = tone ? toneSettings(10.0f) : AppSettings();
        if (tone) s.tone.bands[3].gainDb = 6.0f;
        s.reverb = 1.0f;
        e.applySettings(s);
        e.prepare(sr, block);
        const int total = (int) (sr * 3.0);
        std::vector<float> in((size_t) total), l((size_t) total), r((size_t) total);
        for (int i = 0; i < total; ++i) in[(size_t) i] = 0.25f * (float) std::sin(2.0 * kPi * 220.0 * i / sr);
        for (int pos = 0; pos < total; pos += block) {
            if (pos == (int) sr) e.setMode(Mode::Sing);
            if (pos == (int) (2 * sr)) e.setMode(Mode::Talk);
            e.processBlock(in.data() + pos, l.data() + pos, r.data() + pos, block, pos / sr);
        }
        auto step = [&](int a, int b) {
            float m = 0.0f;
            for (int i = a; i < b; ++i) m = juce::jmax(m, std::fabs(l[(size_t) i] - l[(size_t) i - 1]), std::fabs(r[(size_t) i] - r[(size_t) i - 1]));
            return m;
        };
        const int fade = (int) (0.040 * sr);
        const float steady = juce::jmax(step((int) (0.5 * sr), (int) sr), step((int) sr + fade + 2000, (int) (2 * sr)));
        const float t = juce::jmax(step((int) sr - 64, (int) sr + fade + 64), step((int) (2 * sr) - 64, (int) (2 * sr) + fade + 64));
        return std::make_pair(steady, t);
    };
    const auto plain = run(false), toned = run(true);
    const bool ok = toned.second <= toned.first * 1.10f + 1.0e-4f;
    report("목소리 톤: talk <-> sing switch with the tone on stays within the steady sample step (no click)", ok,
           "tone on: steady " + juce::String(toned.first, 5) + " switch " + juce::String(toned.second, 5) + " | tone off: steady "
               + juce::String(plain.first, 5) + " switch " + juce::String(plain.second, 5));
}

// MR (and the harmony track) are not touched by the tone: MR alone, tone on vs off, same output
static void testToneLeavesMr()
{
    const auto mrFile = writeSineWav(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_tone_mr.wav"), 48000.0, 220.0, 0.3f, 3.0);
    auto run = [&](bool tone, std::vector<float>& out) {
        SingEngine e(false);
        AppSettings s = tone ? toneSettings(-10.0f) : AppSettings();
        s.mrVolume = 0.5f;
        e.applySettings(s);
        e.setGateThreshold(-200.0f);
        e.prepare(48000.0, 256);
        e.setMode(Mode::Sing);
        e.mr().load(mrFile);
        e.mr().service();
        e.mr().play();
        out.assign(48000 * 2, 0.0f);
        std::vector<float> r(256);
        for (int pos = 0; pos < 48000 * 2; pos += 256) {
            e.mr().service();
            e.processBlock(nullptr, out.data() + pos, r.data(), 256, 0.0);
        }
    };
    std::vector<float> a, b;
    run(false, a);
    run(true, b);
    double diff = 0.0, peak = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff = juce::jmax(diff, (double) std::fabs(a[i] - b[i]));
        peak = juce::jmax(peak, (double) std::fabs(a[i]));
    }
    mrFile.deleteFile();
    report("목소리 톤 is on the voice line only: MR output identical with the tone on", diff == 0.0 && peak > 0.01,
           "max diff " + juce::String(diff, 9) + ", MR peak " + juce::String(peak, 3));
}

// 목소리 맞추기 without a microphone: a short line, nothing changes; status texts fit the plate's line
static void testToneMatchController()
{
    juce::ScopedJuceInitialiser_GUI gui;
    Controller ctl(false, juce::File());
    const auto before = ctl.settings().tone;
    const auto why = ctl.startToneMatch();
    const bool refused = why.isNotEmpty() && ctl.toneMatch().state == ToneMatchStatus::State::Failed && ctl.settings().tone.isNeutral()
                         && !ctl.engine().micTap().wanted.load();
    ctl.setToneTilt(7.0f);
    ctl.resetTone();
    const bool reset = ctl.settings().tone.isNeutral() && ctl.settings().toneTilt == 0.0f;
    // the main window keeps its height (the tone lives in its own window, a button next to 오토튠 열기)
    ui::MainView main(ctl);
    main.setSize(main.preferredSize().x, main.preferredSize().y);
    const bool mainFits = main.getHeight() <= 1028;
    const auto f = theme::font(13.0f);
    const juce::StringArray texts { K("평소처럼 10초 말해 보세요"), K("목소리가 잘 안 들려요. 마이크 가까이에서 다시 해 보세요"),
                                    K("주변 소리가 커요. 조용한 곳에서 다시 해 보세요"), K("맞췄어요. 자세히에서 더 고칠 수 있어요"),
                                    K("마이크가 꺼져 있어요"), K("꺼짐 · 원래 목소리"), K("원래 목소리 그대로"), K("적용 중 · 말·노래 모두") };
    float widest = 0.0f;
    juce::String which;
    for (const auto& t : texts)
        if (theme::textWidth(t, f) > widest) { widest = theme::textWidth(t, f); which = t; }
    // narrowest case: the result line next to 되돌리기 (460 - 88 - 10)
    const bool fits = widest <= 460.0f - 98.0f && theme::textWidth(texts[0], f) <= 200.0f;
    report("목소리 맞추기 without a microphone: refused with one line, nothing changed; 처음대로; status texts fit; main height <= 1028",
           refused && reset && fits && mainFits && before.isNeutral(),
           "\"" + why + "\" | widest '" + which + "' " + juce::String(widest, 1) + " px (room 362) | main height "
               + juce::String(main.getHeight()));
}

// ------------------------------------------------------------------ 심플 / 고급 (the screen, not the sound)
// the setting: 심플 by default, saved as "ui": { "view": ... }, an old file without it reads as 심플; the
// Controller saves a switch like any other change
static void testViewModeSaved()
{
    const auto dir = freshTestDir("view_mode");
    const auto f = dir.getChildFile("settings.json");
    AppSettings d;
    const bool defSimple = !d.advancedView;
    AppSettings a;
    a.advancedView = true;
    a.saveTo(f);
    const auto text = f.loadFileAsString();
    bool ok1 = false;
    const auto back = AppSettings::loadFrom(f, &ok1);
    // an older file: the same JSON without the "ui" part
    auto v = juce::JSON::parse(text);
    if (auto* o = v.getDynamicObject()) o->removeProperty("ui");
    const auto old = dir.getChildFile("old.json");
    old.replaceWithText(juce::JSON::toString(v));
    const auto oldBack = AppSettings::loadFrom(old);
    // through the Controller: switch, save, a new Controller reads it back
    const auto cf = dir.getChildFile("ctl.json");
    bool ctlBack = false, ctlBackSimple = false;
    {
        juce::ScopedJuceInitialiser_GUI gui;
        {
            Controller c(false, cf);
            c.setAdvancedView(true);
            c.saveNow();
        }
        {
            Controller c(false, cf);
            ctlBack = c.advancedView();
            c.setAdvancedView(false);
            c.saveNow();
        }
        Controller c(false, cf);
        ctlBackSimple = !c.advancedView();
    }
    const bool ok = defSimple && ok1 && back.advancedView && back == a && text.contains("\"view\": \"advanced\"") && !oldBack.advancedView
                    && ctlBack && ctlBackSimple;
    report("심플 / 고급 saved: default 심플, 고급 round trip, old file = 심플, Controller switch saved and restored", ok,
           juce::String("default simple=") + (defSimple ? "1" : "0") + " saved advanced read back=" + (back.advancedView ? "1" : "0")
               + " equal=" + (back == a ? "1" : "0") + " old file simple=" + (!oldBack.advancedView ? "1" : "0") + " controller 고급->"
               + (ctlBack ? "1" : "0") + " 심플->" + (ctlBackSimple ? "1" : "0"));
}

// every window built with many non-default values; the main window's [심플 | 고급] switched both ways (and every
// other window following): not one setting moves, the engine keeps what it had, the windows change height
// (심플 never taller than 고급, and within a 1080p screen's work area)
static void testViewModeLeavesSettings()
{
    juce::ScopedJuceInitialiser_GUI gui;
    Controller ctl(false, juce::File());
    auto& s = ctl.settings();
    const auto song = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_view_mode.wav");
    ctl.songs().add(song).key = 5;
    s.currentSongId = ctl.songs().songs[0].id;
    s.reverb = 0.47f;
    s.micGainDb = -5.0f;
    s.voiceVolumeDb = 2.0f;
    s.mrVolume = 0.61f;
    s.gateThresholdDb = -52.0f;
    s.harmony = true;
    s.harmonyVoices[1].enabled = true;
    s.harmonyVoices[1].pan = -0.4f;
    s.harmonyVoices[0].levelDb = -13.5f;
    s.voicePreset = "female";
    s.voiceAdjust["female"] = { 3, 0.8f };
    s.voiceHigh = true;
    s.tune.retuneSpeed = 35.0f;
    s.tune.humanize = 22.0f;
    s.tune.transpose = 2;
    s.toneTilt = 4.5f;
    s.tone.bands[2].gainDb = 3.0f;
    s.loopApp = "chrome.exe";
    s.loopOffsetMs = 12.0f;
    s.recordStems = false;
    route::setBusGain(s, BusB1, 0.708f);
    route::setBusMute(s, BusA2, true);
    route::setCellGain(s, SrcVoice, BusA1, 0.5f);
    ctl.settingsChanged();
    const auto before = s;
    const auto tuneBefore = ctl.engine().tuneMeter().targetMidi;   // nothing running: just must not move either
    juce::ignoreUnused(tuneBefore);

    ui::MainView main(ctl);
    ui::TuneView tune(ctl);
    tune.setDetailed(true);
    ui::ToneView tone(ctl);
    tone.setOpen(true);
    ui::SettingsView settings(ctl, [] { return juce::String(); });
    ui::RoutingView routing(ctl);
    ui::HarmonyView harmony(ctl);
    ui::SongsView songs(ctl);
    ui::VoiceAdjustView adjust(ctl);
    struct Row { const char* name; juce::Component* v; std::function<juce::Point<int>()> pref; std::function<void()> apply; int h[2] {}; };
    std::vector<Row> rows {
        { "main", &main, [&] { return main.preferredSize(); }, [&] { main.applyViewMode(); } },
        { "tune", &tune, [&] { return tune.preferredSize(); }, [&] { tune.applyViewMode(); } },
        { "tone", &tone, [&] { return tone.preferredSize(); }, [&] { tone.applyViewMode(); } },
        { "settings", &settings, [&] { return settings.preferredSize(); }, [&] { settings.applyViewMode(); } },
        { "routing", &routing, [&] { return routing.preferredSize(); }, [] {} },
        { "harmony", &harmony, [&] { return harmony.preferredSize(); }, [&] { harmony.applyViewMode(); } },
        { "songs", &songs, [&] { return songs.preferredSize(); }, [] {} },
        { "voice adjust", &adjust, [&] { return adjust.preferredSize(); }, [&] { adjust.applyViewMode(); } },
    };
    auto follow = [&](int mode) {   // the change message, without a message loop
        for (auto& r : rows) {
            r.apply();
            const auto p = r.pref();
            r.v->setSize(p.x, p.y);
            r.h[mode] = p.y;
        }
    };
    follow(0);   // starts 심플 (the default)
    const bool startSimple = main.isSimple() && !ctl.advancedView() && main.viewToggle().selected() == 0;
    main.viewToggle().setSelected(1, true);   // a click on 고급
    follow(1);
    auto mid = s;
    const bool flagOn = mid.advancedView;
    mid.advancedView = before.advancedView;
    const bool same1 = mid == before;
    main.viewToggle().setSelected(0, true);   // back to 심플
    follow(0);
    const bool same2 = s == before;
    bool heights = true;
    juce::String detail;
    for (auto& r : rows) {
        const bool good = r.h[0] <= r.h[1] && r.h[0] <= 1040;
        heights = heights && good;
        detail << r.name << " " << r.h[0] << "/" << r.h[1] << (good ? "" : " BAD") << ", ";
    }
    // the tune window keeps its own 간단 / 자세히 choice for 고급
    tune.applyViewMode();
    const bool tuneSimpleInSimple = !tune.isDetailed();
    ctl.setAdvancedView(true);
    tune.applyViewMode();
    const bool tuneDetailBack = tune.isDetailed();
    ctl.setAdvancedView(false);
    const bool ok = startSimple && flagOn && same1 && same2 && heights && tuneSimpleInSimple && tuneDetailBack;
    report("심플 / 고급 switch leaves every setting as it was (both ways), 심플 never taller than 고급 and <= 1040 px", ok,
           juce::String("start simple=") + (startSimple ? "1" : "0") + " 고급 flag=" + (flagOn ? "1" : "0") + " settings same after 고급="
               + (same1 ? "1" : "0") + " after 심플=" + (same2 ? "1" : "0") + " | 오토튠 자세히 kept for 고급=" + (tuneDetailBack ? "1" : "0")
               + " | heights 심플/고급: " + detail);
}

// 심플: every visible text's rendered ink in the middle of its box: above / below within 1 px for every text,
// left / right within 1 px for the centred ones (buttons, switches, chips, centred labels)
static void testSimpleInkCentred()
{
    juce::ScopedJuceInitialiser_GUI gui;
    theme::LookAndFeel lnf;
    juce::LookAndFeel::setDefaultLookAndFeel(&lnf);
    {
        Controller ctl(false, juce::File());
        ctl.settings().voicePreset = "female";
        std::vector<std::pair<const char*, std::unique_ptr<juce::Component>>> views;
        auto add = [&views](const char* n, auto* v) {
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            views.emplace_back(n, std::unique_ptr<juce::Component>(v));
        };
        auto* mv = new ui::MainView(ctl);
        mv->setDemo(true);
        add("main", mv);
        add("tune", new ui::TuneView(ctl));
        add("tone", new ui::ToneView(ctl));
        add("settings", new ui::SettingsView(ctl, [] { return juce::String(); }));
        add("harmony", new ui::HarmonyView(ctl));
        add("voice adjust", new ui::VoiceAdjustView(ctl));
        int n = 0;
        float mx = 0.0f, my = 0.0f;
        juce::String bad;
        for (auto& [name, v] : views)
            for (const auto& k : ui::inkChecks(*v)) {
                ++n;
                mx = juce::jmax(mx, std::abs(k.dx));
                my = juce::jmax(my, std::abs(k.dy));
                if (std::abs(k.dx) > 1.0f || std::abs(k.dy) > 1.0f)
                    bad << " " << name << ":" << k.what << " " << juce::String(k.dx, 1) << "/" << juce::String(k.dy, 1);
            }
        report("심플: every shown text's ink centred in its box (left/right and above/below within 1 px)", n > 40 && bad.isEmpty(),
               juce::String(n) + " texts in 6 windows, largest left/right " + juce::String(mx, 1) + " px, above/below "
                   + juce::String(my, 1) + " px" + (bad.isEmpty() ? juce::String() : " | off:" + bad));
    }
    juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
}

#include "RoutingTests.h"

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && juce::String(argv[1]) == "--routing") {   // the 소리 길 tests alone
        testRouting();
        std::printf("routing: %d failure(s)\n", failures);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 1 && juce::String(argv[1]) == "--key-memory") return keyMemory();
    if (argc > 1 && juce::String(argv[1]) == "--key-follow") {   // the key-follow test alone, N times in a row
        const int n = argc > 2 ? juce::jmax(1, juce::String(argv[2]).getIntValue()) : 20;
        for (int i = 0; i < n; ++i) testKeyFollowsHeard();
        std::printf("key-follow x%d: %d failure(s)\n", n, failures);
        return failures == 0 ? 0 : 1;
    }
    std::printf("SingModeTests (%s)\n", SINGMODE_DSP_KIND);
    testCrossfade();
    testDrift(+0.001, 48000, 48000, 128, 480);
    testDrift(-0.001, 48000, 48000, 128, 480);
    testDrift(+0.001, 48000, 48000, 480, 128);
    testDrift(-0.001, 48000, 44100, 256, 441);
    testMrLevel(48000.0);
    testMrLevel(44100.0);
    testSettings();
    testNoNaN();
    testMonitorFadeIn();
    testLatencyProbe();
    testScale();
    testSongs();
    testTrackSync();
    testLoopDelay();
    testHarmonyMix();
    testHarmonyTranspose();
    testRecordFiles();
    testRecordStemsOverZero();
    testRecordMixOnly();
    testRecordOverflow();
    testRecordDiskAndFolder();
    testRecordLimitsAndRestart();
    testRecordNamesAndSettings();
    testMicGain();
    testVoiceVolume();
    testGainStepNoClick();
    testMeters();
    testLevelSettings();
    testRawFollowsVoiceDelay();
    testDefaultRecordFolder();
    testLegacyRecordFolder();
    testRecordFolderCollisions();
    testHotkeyPlan();
    testRecordKeyOutcome();
    testRecordNeedsDevice();
    testVoicePresetParams();
    testVoiceChangerTalkExact();
    testVoiceChangerNoClick();
    testVoiceChangerRawAndLatency();
    testVoiceSettings();
    testDeviceChoice();
    testVoiceChangerMeasureTalk();
    testVoiceChangerMeasureSing();
    testVoiceChangerCpu();
    testKeyShiftSongs();
    testKeyShiftBuffer();
    testKeyShiftZeroIdentical();
    testKeyShiftSwap();
    testKeyShiftSwapLevel();
    testKeyShiftCancel();
    testKeyShiftRefusesLong();
    testKeyShiftController();
    testKeyShiftRecording();
    testKeyFollowsHeard();
    testKeyTextsFit();
    testKeyValueGaps();
    testToneSettings();
    testToneTiltMapping();
    testToneNeutralExact();
    testToneNoDelay();
    testToneModeSwitch();
    testToneLeavesMr();
    testToneMatchController();
    testViewModeSaved();
    testViewModeLeavesSettings();
    testSimpleInkCentred();
    testRouting();
    std::printf("%s: %d failure(s)\n", failures == 0 ? "ALL PASS" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
