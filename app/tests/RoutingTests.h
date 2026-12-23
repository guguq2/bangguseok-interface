// RoutingTests.h - 소리 길 (A1 · A2 · B1) tests. Included by TestMain.cpp after its helpers
// (report, kPi, writeSineWav). No devices, no sound.
#pragma once

#if SINGMODE_HAVE_LEGACY_ENGINE
 #include "core/LegacySingEngine.h"
#endif

#include <cstring>
#include <functional>

namespace rt {

static juce::File tempFile(const char* name) { return juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name); }

// amplitude of one frequency (least squares fit of a sine and a cosine)
static double toneAmplitude(const float* x, int n, double hz, double sr)
{
    double sc = 0, ss = 0, cc = 0, xs = 0, xc = 0;
    for (int i = 0; i < n; ++i) {
        const double w = 2.0 * kPi * hz * i / sr;
        const double s = std::sin(w), c = std::cos(w);
        ss += s * s;
        cc += c * c;
        sc += s * c;
        xs += x[i] * s;
        xc += x[i] * c;
    }
    const double det = ss * cc - sc * sc;
    if (std::abs(det) < 1e-12) return 0.0;
    const double a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    return std::sqrt(a * a + b * b);
}

// residual after the best sine fit, relative to the sine (dB)
static double residualDb(const float* x, int n, double hz, double sr)
{
    double sc = 0, ss = 0, cc = 0, xs = 0, xc = 0;
    for (int i = 0; i < n; ++i) {
        const double w = 2.0 * kPi * hz * i / sr;
        const double s = std::sin(w), c = std::cos(w);
        ss += s * s; cc += c * c; sc += s * c; xs += x[i] * s; xc += x[i] * c;
    }
    const double det = ss * cc - sc * sc;
    const double a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    double res = 0, sig = 0;
    for (int i = 0; i < n; ++i) {
        const double w = 2.0 * kPi * hz * i / sr;
        const double fit = a * std::sin(w) + b * std::cos(w);
        res += (x[i] - fit) * (x[i] - fit);
        sig += fit * fit;
    }
    return 10.0 * std::log10(juce::jmax(1e-30, res) / juce::jmax(1e-30, sig));
}

}  // namespace rt

// ------------------------------------------------------------------ R1. B1 + recording bit-exact vs the old engine
// The engine before the routing (dbc80b2) is compiled in as sm::legacy::LegacySingEngine. Both engines get
// the same settings and the same input; at the default routing the send (B1) and all seven recording
// channels must be bit-identical, also while values change and the mode switches.
static void testRoutingBitExact()
{
#if SINGMODE_HAVE_LEGACY_ENGINE
    const double sr = 48000.0;
    const int block = 480;
    const auto mrF = writeSineWav(rt::tempFile("singmode_rt_mr.wav"), sr, 220.0, 0.3f, 8.0);
    const auto hF = writeSineWav(rt::tempFile("singmode_rt_h.wav"), sr, 330.0, 0.25f, 8.0);

    struct Case {
        const char* name;
        std::function<void(AppSettings&)> setup;
        bool loop, monitor, sing;
        std::function<void(AppSettings&)> change;   // applied to both at 1 s (may be empty)
        bool modeSwitch;                             // switch talk <-> sing at 1.5 s
    };
    const std::vector<Case> cases = {
        { "defaults (talk, MR + harmony track, A1 on)", [](AppSettings&) {}, false, true, false, nullptr, false },
        { "sing, harmony, reverb, odd volumes", [](AppSettings& s) {
              s.harmony = true; s.reverb = 0.3f; s.voiceVolumeDb = 3.0f; s.mrVolume = 0.33f; s.harmonyTrackVolume = 0.6f; },
          false, true, true, nullptr, false },
        { "A1 off, voice -24 dB, MR 1.0", [](AppSettings& s) { s.voiceVolumeDb = -24.0f; s.mrVolume = 1.0f; s.monitorVoiceOn = false; },
          false, false, false, nullptr, false },
        { "program's sound, sing only, mode switch", [](AppSettings& s) { s.loopVolume = 0.8f; s.loopInTalk = false; },
          true, true, false, nullptr, true },
        { "program's sound in talk too, offset", [](AppSettings& s) { s.loopVolume = 0.5f; s.loopInTalk = true; s.loopOffsetMs = 12.0f; },
          true, true, false, nullptr, false },
        { "values change while running", [](AppSettings& s) { s.harmony = true; },
          true, true, true,
          [](AppSettings& s) { s.mrVolume = 0.2f; s.voiceVolumeDb = -6.0f; s.harmonyTrackVolume = 1.0f; s.loopVolume = 0.1f; s.monitorVoiceOn = false;
                               s.loopInTalk = true; },
          true },
        { "old settings.json (no routing object) loaded", [](AppSettings& s) {
              AppSettings old;
              old.mrVolume = 0.6f; old.voiceVolumeDb = -3.0f; old.monitorMrOn = false; old.monitorMrVolume = 0.4f; old.loopVolume = 0.7f;
              auto v = old.toVar();
              v.getDynamicObject()->removeProperty("routing");
              v.getDynamicObject()->setProperty("version", 1);
              s = AppSettings::fromVar(juce::JSON::parse(juce::JSON::toString(v)));
          },
          true, true, true, nullptr, true },
    };

    for (const auto& c : cases) {
        AppSettings s;
        s.tune.bypass = false;
        c.setup(s);
        SingEngine e(false);
        legacy::LegacySingEngine o(false);
        e.applySettings(s);
        o.applySettings(s);
        e.prepare(sr, block);
        o.prepare(sr, block);
        e.setMode(c.sing ? Mode::Sing : Mode::Talk);
        o.setMode(c.sing ? Mode::Sing : Mode::Talk);
        e.mr().load(mrF, hF);
        o.mr().load(mrF, hF);
        e.mr().service();
        o.mr().service();
        e.mr().play();
        o.mr().play();
        if (c.monitor) {
            e.monitorFifo().configure(sr, sr, 1024);
            o.monitorFifo().configure(sr, sr, 1024);
            e.setMonitorActive(true);
            o.setMonitorActive(true);
        }
        if (c.loop) {
            e.setLoopActive(true);
            o.setLoopActive(true);
            e.setLoopDelayMs(40.0 + s.loopOffsetMs);
            o.setLoopDelayMs(40.0 + s.loopOffsetMs);
        }
        e.recordTap().arm();
        o.recordTap().arm();

        std::mt19937 rng(11);
        std::uniform_real_distribution<float> u(-0.2f, 0.2f);
        std::vector<float> in((size_t) block), lp((size_t) block), rp((size_t) block);
        std::vector<float> el((size_t) block), er((size_t) block), ol((size_t) block), orr((size_t) block), ml((size_t) block), mr((size_t) block);
        std::vector<std::vector<float>> recE(RecordTap::kChannels, std::vector<float>(4096)), recO(RecordTap::kChannels, std::vector<float>(4096));
        float* pe[RecordTap::kChannels];
        float* po[RecordTap::kChannels];
        for (int k = 0; k < RecordTap::kChannels; ++k) { pe[k] = recE[(size_t) k].data(); po[k] = recO[(size_t) k].data(); }
        long long diffSend = 0, diffRec = 0, recFrames = 0, nonZero = 0;
        const int blocks = (int) (3.0 * sr / block);
        for (int b = 0; b < blocks; ++b) {
            for (int i = 0; i < block; ++i) {
                in[(size_t) i] = 0.3f * (float) std::sin(2.0 * kPi * 196.0 * (b * block + i) / sr) + u(rng);
                lp[(size_t) i] = u(rng);
                rp[(size_t) i] = u(rng);
            }
            if (c.loop) {   // the capture thread's packets
                e.loopFifo().push(lp.data(), rp.data(), block);
                o.loopFifo().push(lp.data(), rp.data(), block);
            }
            if (b == (int) (1.0 * sr / block) && c.change) {
                c.change(s);
                e.applySettings(s);
                o.applySettings(s);
                e.setLoopDelayMs(40.0 + s.loopOffsetMs);
                o.setLoopDelayMs(40.0 + s.loopOffsetMs);
            }
            if (b == (int) (1.5 * sr / block) && c.modeSwitch) {
                const Mode m = e.mode() == Mode::Sing ? Mode::Talk : Mode::Sing;
                e.setMode(m);
                o.setMode(m);
            }
            e.mr().service();
            o.mr().service();
            e.processBlock(in.data(), el.data(), er.data(), block, b * block / sr);
            o.processBlock(in.data(), ol.data(), orr.data(), block, b * block / sr);
            diffSend += (std::memcmp(el.data(), ol.data(), sizeof(float) * (size_t) block) != 0) + (std::memcmp(er.data(), orr.data(), sizeof(float) * (size_t) block) != 0);
            for (int i = 0; i < block; ++i) nonZero += el[(size_t) i] != 0.0f;
            if (c.monitor) {
                e.monitorFifo().pull(ml.data(), mr.data(), block);
                o.monitorFifo().pull(ml.data(), mr.data(), block);
            }
            const int ne = e.recordTap().pop(pe, 4096), no = o.recordTap().pop(po, 4096);
            if (ne != no) ++diffRec;
            for (int k = 0; k < RecordTap::kChannels; ++k)
                if (std::memcmp(pe[k], po[k], sizeof(float) * (size_t) juce::jmin(ne, no)) != 0) ++diffRec;
            recFrames += ne;
        }
        report((juce::String("routing: B1 + recording bit-identical to the old engine: ") + c.name).toRawUTF8(),
               diffSend == 0 && diffRec == 0 && recFrames == (long long) blocks * block && nonZero > blocks * block / 2,
               "differing send blocks=" + juce::String(diffSend) + " differing record blocks=" + juce::String(diffRec) + " recorded frames="
                   + juce::String(recFrames) + " nonzero send samples=" + juce::String(nonZero));
    }
#else
    std::puts("[SKIP] routing: B1, recording and A1 comparisons require the legacy engine (commit dbc80b2)");
#endif
}

// ------------------------------------------------------------------ R2. A1 keeps the old monitor's level
// (not bit-identical: (mr + ht) * g became mr * g + ht * g and the interpolator changed)
static void testRoutingA1Level()
{
#if SINGMODE_HAVE_LEGACY_ENGINE
    const double sr = 48000.0;
    const int block = 480;
    const auto mrF = writeSineWav(rt::tempFile("singmode_rt_mr2.wav"), sr, 1000.0, 0.3f, 4.0);
    const auto hF = writeSineWav(rt::tempFile("singmode_rt_h2.wav"), sr, 1000.0, 0.2f, 4.0);
    AppSettings s;
    s.monitorVoiceVolume = 0.3f;
    s.monitorMrVolume = 0.4f;
    s.harmonyTrackVolume = 0.7f;
    // the old keys were set directly: bring the cells along as loading a 0.4.x file does (the app's own
    // controls go through route::setMrRowGain, which moves the harmony track cell with "MR 듣기")
    route::migrateFromLegacy(s);
    SingEngine e(false);
    legacy::LegacySingEngine o(false);
    e.applySettings(s);
    o.applySettings(s);
    e.prepare(sr, block);
    o.prepare(sr, block);
    for (auto* m : { &e.mr(), &o.mr() }) { m->load(mrF, hF); m->service(); m->play(); }
    e.monitorFifo().configure(sr, sr, 1024);
    o.monitorFifo().configure(sr, sr, 1024);
    e.setMonitorActive(true);
    o.setMonitorActive(true);
    std::vector<float> in((size_t) block), l((size_t) block), r((size_t) block), a((size_t) block), b2((size_t) block);
    std::vector<float> ea, oa;
    for (int b = 0; b < (int) (3.0 * sr / block); ++b) {
        for (int i = 0; i < block; ++i) in[(size_t) i] = 0.25f * (float) std::sin(2.0 * kPi * 500.0 * (b * block + i) / sr);
        e.mr().service();
        o.mr().service();
        e.processBlock(in.data(), l.data(), r.data(), block, b * block / sr);
        o.processBlock(in.data(), l.data(), r.data(), block, b * block / sr);
        e.monitorFifo().pull(a.data(), b2.data(), block);
        ea.insert(ea.end(), a.begin(), a.end());
        o.monitorFifo().pull(a.data(), b2.data(), block);
        oa.insert(oa.end(), a.begin(), a.end());
    }
    const int from = (int) (1.0 * sr), n = (int) (1.5 * sr);
    double worst = 0.0;
    juce::String detail;
    for (double hz : { 500.0, 1000.0 }) {
        const double x = rt::toneAmplitude(ea.data() + from, n, hz, sr), y = rt::toneAmplitude(oa.data() + from, n, hz, sr);
        const double db = 20.0 * std::log10(x / y);
        worst = juce::jmax(worst, std::abs(db));
        detail << juce::String(hz, 0) << " Hz new=" << juce::String(x, 5) << " old=" << juce::String(y, 5) << " (" << juce::String(db, 4) << " dB) ";
    }
    report("routing: A1 at defaults = the old monitor's level (voice 500 Hz, MR + harmony track 1 kHz)", worst <= 0.01, detail);
#endif
}

// ------------------------------------------------------------------ R3. settings: migration, round trip, old keys win
static void testRoutingSettings()
{
    {   // a file from 0.4.x (no "routing"): the cells copy the old behaviour
        AppSettings old;
        old.outputName = "CABLE Input (VB-Audio Virtual Cable)";
        old.monitorName = K("헤드폰");
        old.monitorVoiceOn = true;
        old.monitorVoiceVolume = 0.3f;
        old.monitorMrOn = false;
        old.monitorMrVolume = 0.4f;
        old.mrVolume = 0.6f;
        old.voiceVolumeDb = -3.0f;
        old.loopVolume = 0.7f;
        auto v = old.toVar();
        v.getDynamicObject()->removeProperty("routing");
        v.getDynamicObject()->setProperty("version", 1);
        const auto f = rt::tempFile("singmode_rt_old.json");
        f.replaceWithText(juce::JSON::toString(v));
        const auto s = AppSettings::loadFrom(f);
        bool ok = route::busDevice(s, BusB1) == old.outputName && route::busDevice(s, BusA1) == old.monitorName && route::busDevice(s, BusA2).isEmpty();
        ok = ok && route::cellOn(s, SrcVoice, BusB1) && route::cellOn(s, SrcMr, BusB1) && route::cellOn(s, SrcHarm, BusB1) && route::cellOn(s, SrcProg, BusB1);
        ok = ok && route::cellGain(s, SrcMr, BusB1) == 0.6f && route::cellGain(s, SrcProg, BusB1) == 0.7f && route::cellGain(s, SrcHarm, BusB1) == 1.0f
             && std::abs(route::cellGain(s, SrcVoice, BusB1) - juce::Decibels::decibelsToGain(-3.0f)) < 1e-7f;
        ok = ok && route::cellOn(s, SrcVoice, BusA1) && route::cellGain(s, SrcVoice, BusA1) == 0.3f;
        ok = ok && !route::cellOn(s, SrcMr, BusA1) && !route::cellOn(s, SrcHarm, BusA1) && route::cellGain(s, SrcHarm, BusA1) == 0.4f;   // followed "MR 듣기"
        ok = ok && !route::cellOn(s, SrcProg, BusA1);
        for (int src = 0; src < kRouteSrcs; ++src) ok = ok && !route::cellOn(s, src, BusA2);
        for (int b = 0; b < kRouteBuses; ++b) ok = ok && route::busGain(s, b) == 1.0f && !route::busMute(s, b);
        report("routing settings: 0.4.x file -> B1 = output, A1 = monitor, harmony track on A1 follows MR 듣기, A2 off", ok, "");
        f.deleteFile();
    }
    {   // round trip of every new value; the old keys are still written (an older app reads them)
        AppSettings a;
        route::setBusDevice(a, BusA2, K("스피커 (Test)"));
        route::setBusDevice(a, BusA1, K("헤드폰 (Test)"));
        route::setCellOn(a, SrcProg, BusA2, true);
        route::setCellGain(a, SrcProg, BusA2, 0.125f);
        route::setMrRowOn(a, BusA2, true);
        route::setMrRowGain(a, BusA2, 0.5f);
        route::setCellOn(a, SrcHarm, BusB1, false);
        route::setCellGain(a, SrcHarm, BusA1, 0.2f);
        route::setCellGain(a, SrcVoice, BusB1, juce::Decibels::decibelsToGain(4.5f));
        route::setBusGain(a, BusB1, 0.5f);
        route::setBusMute(a, BusA2, true);
        const auto f = rt::tempFile("singmode_rt_rt.json");
        a.saveTo(f);
        bool ok2 = false;
        const auto b = AppSettings::loadFrom(f, &ok2);
        const auto parsed = juce::JSON::parse(f);
        const bool oldKeys = (int) parsed["version"] == 2 && parsed["devices"]["monitor"].toString() == K("헤드폰 (Test)")
                             && parsed["devices"]["output"].toString() == a.outputName && parsed["song"].hasProperty("mrVolume")
                             && parsed["song"].hasProperty("voiceOn") && parsed["song"].hasProperty("mrMonitorVolume") && parsed["routing"].isObject();
        const bool same = ok2 && a == b && route::cellGain(b, SrcProg, BusA2) == 0.125f && route::cellOn(b, SrcHarm, BusA2) && route::cellGain(b, SrcHarm, BusA2) == 0.5f
                          && !route::cellOn(b, SrcHarm, BusB1) && route::cellGain(b, SrcHarm, BusA1) == 0.2f && route::busGain(b, BusB1) == 0.5f
                          && route::busMute(b, BusA2) && route::busDevice(b, BusA2) == K("스피커 (Test)") && std::abs(b.voiceVolumeDb - 4.5f) < 1e-4f;
        report("routing settings: round trip (cells, masters, mutes, A2 device) and old keys kept", same && oldKeys,
               "loaded=" + juce::String((int) ok2) + " equal=" + juce::String((int) (a == b)) + " oldKeys=" + juce::String((int) oldKeys));
        // the old keys win over their mirrors in "routing" (an older app may have changed them)
        auto v = a.toVar();
        v["song"].getDynamicObject()->setProperty("mrVolume", 0.25);
        const auto c = AppSettings::fromVar(v);
        report("routing settings: old key wins over its mirror (MR -> B1 = song.mrVolume)", c.mrVolume == 0.25f && route::cellGain(c, SrcMr, BusB1) == 0.25f
                   && c.routing.cell[SrcMr][BusB1].gain == 0.25f,
               "mrVolume=" + juce::String(c.mrVolume) + " cell=" + juce::String(route::cellGain(c, SrcMr, BusB1)));
        f.deleteFile();
    }
    {   // a default AppSettings saved and loaded: unchanged
        AppSettings d;
        const auto f = rt::tempFile("singmode_rt_def.json");
        d.saveTo(f);
        const auto e = AppSettings::loadFrom(f);
        report("routing settings: defaults survive save / load", d == e, "");
        f.deleteFile();
    }
}

// ------------------------------------------------------------------ R4. every cell's level and switch, bus master and mute
static void testRoutingCellGains()
{
    const double sr = 48000.0;
    const int block = 480;
    const double hz = 1000.0;
    const auto mrF = writeSineWav(rt::tempFile("singmode_rt_mr3.wav"), sr, hz, 0.2f, 4.0);
    const auto hF = writeSineWav(rt::tempFile("singmode_rt_h3.wav"), sr, hz, 0.2f, 4.0);
    const auto silentF = writeSineWav(rt::tempFile("singmode_rt_silent.wav"), sr, hz, 0.0f, 4.0);

    // runs 0.6 s with only the given cells on; returns the 1 kHz amplitude per bus and whether the
    // buses that should be silent were exactly 0 in the last 0.4 s
    struct Result { double amp[kRouteBuses] {}; bool exactZero[kRouteBuses] {}; };
    auto run = [&](const std::function<void(AppSettings&)>& cfg, int src) {
        AppSettings s;
        s.tone.bypass = true;
        s.tune.bypass = true;
        s.harmony = false;
        s.reverb = 0.0f;
        s.loopInTalk = true;
        s.harmonyTrackVolume = 1.0f;
        for (int a = 0; a < kRouteSrcs; ++a)
            for (int b = 0; b < kRouteBuses; ++b) route::setCellOn(s, a, b, false);
        cfg(s);
        SingEngine e(false);
        e.applySettings(s);
        e.setGateThreshold(-200.0f);
        e.prepare(sr, block);
        if (src == SrcMr || src == SrcHarm) {
            if (src == SrcMr) e.mr().load(mrF, juce::File());
            else e.mr().load(silentF, hF);   // the harmony track alone (a silent MR carries it)
            e.mr().service();
            e.mr().play();
        }
        if (src == SrcProg) {
            e.setLoopActive(true);
            e.setLoopDelayMs(0.0);
        }
        for (int b = 0; b < kRouteBuses; ++b) {
            if (route::isSend(b)) continue;
            e.busBridge(b).configure(sr, sr, 1024);
            e.setBusActive(b, true);
        }
        std::vector<float> in((size_t) block), lp((size_t) block), l((size_t) block), r((size_t) block), a((size_t) block), a2((size_t) block);
        std::vector<float> out[kRouteBuses];
        long long t = 0;
        for (int blk = 0; blk < (int) (0.6 * sr / block); ++blk) {
            for (int i = 0; i < block; ++i, ++t) {
                const float x = 0.2f * (float) std::sin(2.0 * kPi * hz * (double) t / sr);
                in[(size_t) i] = src == SrcVoice ? x : 0.0f;
                lp[(size_t) i] = x;
            }
            if (src == SrcProg) e.loopFifo().push(lp.data(), lp.data(), block);
            e.mr().service();
            e.processBlock(in.data(), l.data(), r.data(), block, 0.0);
            out[BusB1].insert(out[BusB1].end(), l.begin(), l.end());
            for (int b = 0; b < kRouteBuses; ++b) {
                if (route::isSend(b)) continue;
                e.busBridge(b).pull(a.data(), a2.data(), block);
                out[b].insert(out[b].end(), a.begin(), a.end());
            }
        }
        Result res;
        const int from = (int) (0.2 * sr), n = (int) out[BusB1].size() - from;
        for (int b = 0; b < kRouteBuses; ++b) {
            res.amp[b] = rt::toneAmplitude(out[b].data() + from, n, hz, sr);
            res.exactZero[b] = true;
            for (int i = from; i < (int) out[b].size(); ++i) res.exactZero[b] = res.exactZero[b] && out[b][(size_t) i] == 0.0f;
        }
        return res;
    };

    double worstDb = 0.0;
    int zeroFails = 0, checks = 0;
    juce::String worstAt;
    for (int src = 0; src < kRouteSrcs; ++src)
        for (int bus = 0; bus < kRouteBuses; ++bus) {
            const auto ref = run([&](AppSettings& s) { route::setCellOn(s, src, bus, true); route::setCellGain(s, src, bus, 1.0f); }, src);
            for (double db : { -6.0, -20.0, -0.5 }) {
                const auto got = run([&](AppSettings& s) { route::setCellOn(s, src, bus, true); route::setCellGain(s, src, bus, (float) juce::Decibels::decibelsToGain(db)); }, src);
                const double err = 20.0 * std::log10(got.amp[bus] / ref.amp[bus]) - db;
                if (std::abs(err) > worstDb) { worstDb = std::abs(err); worstAt = route::srcName(src) + " -> " + route::busId(bus) + " " + juce::String(db, 1) + " dB"; }
                for (int k = 0; k < kRouteBuses; ++k)
                    if (k != bus) { ++checks; zeroFails += got.exactZero[k] ? 0 : 1; }
                ++checks;
                zeroFails += got.exactZero[bus] ? 1 : 0;   // the cell itself is not silent
            }
            const auto off = run([&](AppSettings& s) { route::setCellOn(s, src, bus, false); route::setCellGain(s, src, bus, 1.0f); }, src);
            for (int k = 0; k < kRouteBuses; ++k) { ++checks; zeroFails += off.exactZero[k] ? 0 : 1; }
        }
    report("routing: every cell's level within 0.01 dB of the setting (4 sources x 3 buses x 3 levels)", worstDb <= 0.01,
           "worst error=" + juce::String(worstDb, 5) + " dB at " + worstAt);
    report("routing: switched-off cells give exactly 0, the others are silent where they are not routed", zeroFails == 0,
           juce::String(checks) + " checks, failures=" + juce::String(zeroFails));

    // bus master and mute (voice on every bus at 0 dB)
    const auto all = [](AppSettings& s) { for (int b = 0; b < kRouteBuses; ++b) { route::setCellOn(s, SrcVoice, b, true); route::setCellGain(s, SrcVoice, b, 1.0f); } };
    const auto ref = run(all, SrcVoice);
    const auto mast = run([&](AppSettings& s) { all(s); for (int b = 0; b < kRouteBuses; ++b) route::setBusGain(s, b, juce::Decibels::decibelsToGain(-9.0f)); }, SrcVoice);
    const auto muted = run([&](AppSettings& s) { all(s); route::setBusMute(s, BusA2, true); route::setBusMute(s, BusB1, true); }, SrcVoice);
    double wm = 0.0;
    for (int b = 0; b < kRouteBuses; ++b) wm = juce::jmax(wm, std::abs(20.0 * std::log10(mast.amp[b] / ref.amp[b]) + 9.0));
    const bool muteOk = muted.exactZero[BusA2] && muted.exactZero[BusB1] && !muted.exactZero[BusA1] && std::abs(muted.amp[BusA1] / ref.amp[BusA1] - 1.0) < 1e-3;
    report("routing: bus master -9 dB within 0.01 dB on A1 A2 B1; mute = exactly 0, other buses untouched", wm <= 0.01 && muteOk,
           "master error=" + juce::String(wm, 5) + " dB mute ok=" + juce::String((int) muteOk));

    // the program's sound kept off a bus (feedback guard) while the rest stays
    {
        AppSettings s;
        route::setCellOn(s, SrcProg, BusA1, true);
        SingEngine e(false);
        e.applySettings(s);
        e.prepare(sr, block);
        e.setLoopActive(true);
        e.setLoopDelayMs(0.0);
        e.setMode(Mode::Sing);
        e.setProgramBlocked(BusB1, true);
        e.busBridge(BusA1).configure(sr, sr, 1024);
        e.setBusActive(BusA1, true);
        std::vector<float> lp((size_t) block), l((size_t) block), r((size_t) block), a((size_t) block), a2((size_t) block);
        double b1 = 0.0, a1 = 0.0;
        long long t = 0;
        for (int blk = 0; blk < 100; ++blk) {
            for (int i = 0; i < block; ++i, ++t) lp[(size_t) i] = 0.2f * (float) std::sin(2.0 * kPi * hz * (double) t / sr);
            e.loopFifo().push(lp.data(), lp.data(), block);
            e.processBlock(nullptr, l.data(), r.data(), block, 0.0);
            e.busBridge(BusA1).pull(a.data(), a2.data(), block);
            if (blk >= 40)
                for (int i = 0; i < block; ++i) { b1 = juce::jmax(b1, (double) std::fabs(l[(size_t) i])); a1 = juce::jmax(a1, (double) std::fabs(a[(size_t) i])); }
        }
        report("routing: feedback guard keeps the program's sound off B1, A1 still gets it", b1 == 0.0 && a1 > 0.1,
               "B1 peak=" + juce::String(b1, 6) + " A1 peak=" + juce::String(a1, 4));
    }
}

// ------------------------------------------------------------------ R5. which bus may open which device (pure)
static void testRoutingDeviceRules()
{
    AppSettings s;
    s.inputName = K("마이크 (USB)");
    s.outputName = "CABLE Input (VB-Audio Virtual Cable)";
    route::setBusDevice(s, BusA1, K("헤드폰"));
    route::setBusDevice(s, BusA2, K("헤드폰"));
    const bool dupA2 = AudioIO::busBlockReason(s, BusA2).isNotEmpty() && AudioIO::busBlockReason(s, BusA1).isEmpty();
    route::setBusDevice(s, BusA2, s.outputName);
    const bool dupB1 = AudioIO::busBlockReason(s, BusA2).isNotEmpty() && route::duplicateOf(s, BusA2) == BusB1;
    route::setBusDevice(s, BusA2, K("스피커"));
    const bool fine = AudioIO::busBlockReason(s, BusA2).isEmpty();
    // the microphone hears this bus (CABLE Output listens to CABLE Input): never opened
    AppSettings m = s;
    m.inputName = "CABLE Output (VB-Audio Virtual Cable)";
    m.outputName = K("스피커");
    route::setBusDevice(m, BusA2, "CABLE Input (VB-Audio Virtual Cable)");
    route::setBusDevice(m, BusA1, {});
    const bool micLoop = AudioIO::busBlockReason(m, BusA2).isNotEmpty();
    report("routing devices: one device per bus (B1 first, then A1, A2), a bus the microphone hears is not opened",
           dupA2 && dupB1 && fine && micLoop,
           "dupA2=" + juce::String((int) dupA2) + " dupB1=" + juce::String((int) dupB1) + " fine=" + juce::String((int) fine) + " micLoop=" + juce::String((int) micLoop));

    const juce::StringArray outs { K("헤드폰"), K("2- USB Audio"), K("3- USB Audio"), "CABLE Input (VB-Audio Virtual Cable)" };
    const bool m1 = route::matchDeviceName(K("헤드폰"), outs) == K("헤드폰");
    const bool m2 = route::matchDeviceName(K("2- 헤드폰"), outs) == K("헤드폰");
    const bool m3 = route::matchDeviceName(K("USB Audio"), outs).isEmpty();   // two candidates: no guess
    const bool m4 = route::matchDeviceName(K("없는 장치"), outs).isEmpty();
    const bool m5 = route::withoutNumberPrefix(K("12- 스피커")) == K("스피커") && route::withoutNumberPrefix(K("2-스피커")) == K("2-스피커");
    report("routing devices: a renumbered device (\"2- ...\") is found again, never guessed between two", m1 && m2 && m3 && m4 && m5,
           juce::String((int) m1) + juce::String((int) m2) + juce::String((int) m3) + juce::String((int) m4) + juce::String((int) m5));
}

// ------------------------------------------------------------------ R6. DriftBridge
// simulated devices: producer (engine) and consumer (an A bus device) callbacks on their own clocks,
// with callback-time jitter; time stamps on the same clock (as nowSec() in AudioIO)
struct BridgeSim {
    double seconds = 3600.0, prodRate = 48000.0, consRate = 48000.0, ppm = 200.0, jitterMs = 1.0;
    int prodBlock = 480, consBlock = 480;
    int under = 0, over = 0, resync = 0, events = 0;
    double ppmEnd = 0.0, settleSec = 60.0, errMinMs = 1e9, errMaxMs = -1e9, adjMin = 1e9, adjMax = -1e9, adjSum = 0.0;
    long long adjN = 0;
    double stallAt = -1.0, stallSec = 0.0;
    double residual = 0.0;   // dB, last 2 s, sine through the bridge

    void run(bool useTimes = true)
    {
        DriftBridge br;
        const int target = 2 * juce::jmax(prodBlock, consBlock, 64) + 256;
        br.configure(prodRate, consRate, target);
        std::mt19937 rng(5);
        std::uniform_real_distribution<double> jit(-jitterMs * 0.001, jitterMs * 0.001);
        const double prodPeriod = prodBlock / (prodRate * (1.0 + ppm * 1e-6));   // the producer's clock is off by ppm
        const double consPeriod = consBlock / consRate;
        std::vector<float> pl((size_t) prodBlock), cl((size_t) consBlock), cr((size_t) consBlock), tail;
        long long pk = 0, ck = 0, produced = 0;
        const double hz = 997.0;
        const double tailFrom = seconds - 2.0;
        while (true) {
            const double tp = pk * prodPeriod, tc = ck * consPeriod;
            if (tp > seconds && tc > seconds) break;
            if (tp <= tc) {
                for (int i = 0; i < prodBlock; ++i) pl[(size_t) i] = 0.5f * (float) std::sin(2.0 * kPi * hz * (double) (produced + i) / prodRate);
                produced += prodBlock;
                br.push(pl.data(), pl.data(), prodBlock, useTimes ? tp + 0.0002 + std::abs(jit(rng)) : -1.0);
                ++pk;
            } else {
                const bool stalled = stallAt >= 0.0 && tc >= stallAt && tc < stallAt + stallSec;
                if (!stalled) {
                    br.pull(cl.data(), cr.data(), consBlock, useTimes ? tc + 0.0002 + std::abs(jit(rng)) : -1.0);
                    if (tc >= settleSec) {
                        // the delay's distance from its set point (time-corrected, as the controller sees it)
                        const double errMs = 1000.0 * br.errorFrames() / prodRate;
                        errMinMs = juce::jmin(errMinMs, errMs);
                        errMaxMs = juce::jmax(errMaxMs, errMs);
                        const double a = br.ratioAdjust() * 1e6;
                        adjMin = juce::jmin(adjMin, a);
                        adjMax = juce::jmax(adjMax, a);
                        adjSum += a;
                        ++adjN;
                    }
                    if (tc >= tailFrom) tail.insert(tail.end(), cl.begin(), cl.end());
                }
                ++ck;
            }
        }
        under = br.underflowCount();
        over = br.overflowCount();
        resync = br.resyncCount();
        events = br.dropoutCount();
        ppmEnd = br.ratioAdjust() * 1e6;
        const double outHz = hz * (1.0 + ppm * 1e-6);   // the consumer plays the producer's sound at the producer's true speed
        residual = tail.size() > 1000 ? rt::residualDb(tail.data(), (int) tail.size(), outHz, consRate) : 0.0;
    }
    double adjMean() const { return adjN > 0 ? adjSum / (double) adjN : 0.0; }
    double adjSpread() const { return adjN > 0 ? juce::jmax(adjMax - adjMean(), adjMean() - adjMin) : 0.0; }   // ppm around the mean
    juce::String text() const
    {
        return "under=" + juce::String(under) + " over=" + juce::String(over) + " resync=" + juce::String(resync) + " correction mean="
               + juce::String(adjMean(), 1) + " ppm (+-" + juce::String(adjSpread(), 1) + " ppm = +-" + juce::String(1200.0 * std::log2(1.0 + adjSpread() * 1e-6), 3)
               + " cent) delay vs set point " + juce::String(errMinMs, 3) + ".." + juce::String(errMaxMs, 3) + " ms";
    }
};

static void testDriftBridge()
{
    {   // 1 hour at +200 ppm and at -200 ppm, 1 ms callback jitter
        for (double ppm : { 200.0, -200.0 }) {
            BridgeSim sim;
            sim.ppm = ppm;
            sim.run();
            // the delay stays within +-0.5 ms of its set point and the pitch within +-0.5 cent (inaudible)
            const bool ok = sim.under == 0 && sim.over == 0 && sim.resync == 0 && std::abs(sim.adjMean() - ppm) < 10.0
                            && sim.errMinMs > -0.5 && sim.errMaxMs < 0.5 && sim.adjSpread() < 290.0;
            report((juce::String("drift bridge: 1 hour at ") + (ppm > 0 ? "+" : "") + juce::String(ppm, 0) + " ppm, 1 ms jitter: no dropouts").toRawUTF8(), ok,
                   sim.text());
        }
    }
    {   // different blocks and rates (headphones at 44.1 kHz with 441-sample blocks, engine 480)
        BridgeSim sim;
        sim.seconds = 600.0;
        sim.consRate = 44100.0;
        sim.consBlock = 441;
        sim.ppm = -150.0;
        sim.jitterMs = 0.0;   // steady callbacks: the residual shows the interpolator itself
        sim.run();
        const bool ok = sim.under == 0 && sim.over == 0 && sim.resync == 0 && sim.residual < -70.0;
        report("drift bridge: 10 min 48 kHz -> 44.1 kHz, blocks 480 / 441, -150 ppm: no dropouts, clean sine (16-tap sinc)", ok,
               sim.text() + " residual=" + juce::String(sim.residual, 1) + " dB");
    }
    {   // small consumer blocks (128) against the engine's 480, +500 ppm, 2 ms jitter
        BridgeSim sim;
        sim.seconds = 600.0;
        sim.consBlock = 128;
        sim.ppm = 500.0;
        sim.jitterMs = 2.0;
        sim.run();
        const bool ok = sim.under == 0 && sim.over == 0 && sim.resync == 0;
        report("drift bridge: 10 min blocks 480 / 128, +500 ppm, 2 ms jitter: no dropouts", ok, sim.text());
    }
    {   // without time stamps (raw fill only) it still holds
        BridgeSim sim;
        sim.seconds = 600.0;
        sim.ppm = 200.0;
        sim.run(false);
        report("drift bridge: 10 min +200 ppm without time stamps (raw fill): no dropouts", sim.under == 0 && sim.over == 0 && sim.resync == 0, sim.text());
    }
    {   // the output device stalls for 2 s: one resync, then clean again
        BridgeSim sim;
        sim.seconds = 300.0;
        sim.stallAt = 100.0;
        sim.stallSec = 2.0;
        sim.run();
        report("drift bridge: a 2 s stall of the output is dropped at once (1 resync), then clean; counted as one dropout",
               sim.resync == 1 && sim.under == 0 && sim.over == 1 && sim.events == 1, sim.text() + " dropouts=" + juce::String(sim.events));
    }
    {   // equal clocks, equal blocks: an exact copy of the input (phase 0 is a pass-through)
        DriftBridge br;
        br.configure(48000.0, 48000.0, 1216);
        std::vector<float> x((size_t) 48000 * 4), y;
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> u(-1.0f, 1.0f);
        for (auto& v : x) v = u(rng);
        std::vector<float> l(480), r(480);
        for (size_t pos = 0; pos + 480 <= x.size(); pos += 480) {
            br.push(x.data() + pos, x.data() + pos, 480);
            br.pull(l.data(), r.data(), 480);
            y.insert(y.end(), l.begin(), l.end());
        }
        int lag = -1;
        for (int d = 0; d < 4000 && lag < 0; ++d)
            if (y[(size_t) (20000 + d)] == x[20000] && y[(size_t) (20001 + d)] == x[20001] && y[(size_t) (20002 + d)] == x[20002]) lag = d;
        bool exact = lag >= 0;
        for (size_t i = 20000; exact && i + (size_t) lag < y.size(); ++i) exact = y[i + (size_t) lag] == x[i];
        report("drift bridge: equal clocks = bit-exact copy (delay = target + one block)", exact && lag == 1216 + 480 - 480,
               "lag=" + juce::String(lag) + " exact=" + juce::String((int) exact) + " under=" + juce::String(br.underflowCount()));
    }
    {   // the kernel: unity at DC for every phase, phase 0 = identity
        DriftBridge br;
        double worstDc = 0.0;
        for (int p = 0; p <= 64; ++p) {
            double sum = 0.0;
            for (int k = 0; k < DriftBridge::kTaps; ++k) sum += br.tapForTest(p / 64.0 * 0.999, k);
            worstDc = juce::jmax(worstDc, std::abs(sum - 1.0));
        }
        bool ident = true;
        for (int k = 0; k < DriftBridge::kTaps; ++k) ident = ident && br.tapForTest(0.0, k) == (k == DriftBridge::kHalf - 1 ? 1.0f : 0.0f);
        report("drift bridge: kernel unity gain at DC on every phase, phase 0 = identity", worstDc < 1e-5 && ident,
               "worst DC error=" + juce::String(worstDc, 8));
    }
}

// ------------------------------------------------------------------ R7. device pickers: B1 -> A1 -> A2, nothing taken
static void testRoutingDevicePicker()
{
    const juce::StringArray outs { K("헤드폰"), "CABLE Input(VB-Audio Virtual Cable)", K("스피커") };
    AppSettings s;
    route::setBusDevice(s, BusB1, outs[1]);
    route::setBusDevice(s, BusA1, outs[0]);
    auto item = [&](int bus, const juce::String& name) {
        for (auto& it : ui::SettingsView::deviceItems(s, bus, outs))
            if (it.name == name) return it;
        return ui::SettingsView::DeviceItem {};
    };
    const auto a1Cable = item(BusA1, outs[1]), a2Head = item(BusA2, outs[0]), a2Cable = item(BusA2, outs[1]), a2Spk = item(BusA2, outs[2]);
    bool ok = !a1Cable.enabled && a1Cable.label.contains(K("B1에서 사용 중")) && !a2Head.enabled && a2Head.label.contains(K("A1에서 사용 중"))
              && !a2Cable.enabled && a2Spk.enabled && a2Spk.label == outs[2];
    for (auto& it : ui::SettingsView::deviceItems(s, BusB1, outs)) ok = ok && it.enabled;   // B1 may pick any
    // a lower bus cannot take a device; nothing else changes
    const bool r1 = route::pickDevice(s, BusA1, outs[1]);
    const bool r2 = route::pickDevice(s, BusA2, outs[0]);
    ok = ok && !r1 && !r2 && s.outputName == outs[1] && s.monitorName == outs[0] && route::busDevice(s, BusA2).isEmpty();
    // B1 picks the headphones: allowed, A1 keeps its setting and is shown as used by B1 (not opened)
    const bool r3 = route::pickDevice(s, BusB1, outs[0]);
    ok = ok && r3 && s.outputName == outs[0] && s.monitorName == outs[0] && AudioIO::busBlockReason(s, BusA1) == K("B1에서 사용 중");
    const bool r4 = route::pickDevice(s, BusA2, outs[2]);
    ok = ok && r4 && route::busDevice(s, BusA2) == outs[2];
    report("routing devices: a lower bus cannot pick a device a higher one has (dimmed, \"B1에서 사용 중\"), no bus is ever cleared",
           ok, "A1 sees CABLE: " + a1Cable.label + " | A2 sees: " + a2Head.label);

    // the grid's column heads say why a bus is silent
    AppSettings h;
    route::setBusMute(h, BusA2, true);
    route::setBusGain(h, BusB1, 0.708f);
    const auto tA2 = ui::SettingsView::busHeadText(h, BusA2), tB1 = ui::SettingsView::busHeadText(h, BusB1), tA1 = ui::SettingsView::busHeadText(h, BusA1);
    report("routing: bus heads show mute and master (A2 듣기 · 음소거, B1 보내기 · -3.0 dB)",
           tA2 == K("A2 듣기 · 음소거") && tB1 == K("B1 보내기 · ") + juce::String::fromUTF8("\xe2\x88\x92") + "3.0 dB" && tA1 == K("A1 듣기"),
           tA1 + " | " + tA2 + " | " + tB1);
}

// ------------------------------------------------------------------ R8. A2 defaults, loading rules
static void testRoutingDefaultsAndLoad()
{
    {   // A2: off, at A1's levels
        AppSettings d;
        bool ok = true;
        for (int src : { (int) SrcVoice, (int) SrcMr, (int) SrcHarm })
            ok = ok && !route::cellOn(d, src, BusA2) && route::cellGain(d, src, BusA2) == route::cellGain(d, src, BusA1);
        ok = ok && !route::cellOn(d, SrcProg, BusA2) && route::cellGain(d, SrcProg, BusA2) == 1.0f;
        report("routing: new A2 cells are off at A1's levels (voice / MR / harmony track -12 dB)", ok,
               "A2 voice=" + juce::String(route::cellGain(d, SrcVoice, BusA2)) + " MR=" + juce::String(route::cellGain(d, SrcMr, BusA2)));
    }
    {   // an older app changed "MR 듣기" (old keys) in a file that has "routing": the harmony track follows;
        // when the old keys are as the mirror says, a harmony track level of its own is kept
        AppSettings a;
        route::setCellGain(a, SrcHarm, BusA1, 0.1f);
        auto v = a.toVar();
        const auto kept = AppSettings::fromVar(juce::JSON::parse(juce::JSON::toString(v)));
        v["song"].getDynamicObject()->setProperty("mrOn", false);
        v["song"].getDynamicObject()->setProperty("mrMonitorVolume", 0.5);
        const auto moved = AppSettings::fromVar(juce::JSON::parse(juce::JSON::toString(v)));
        const bool ok = route::cellGain(kept, SrcHarm, BusA1) == 0.1f && route::cellOn(kept, SrcHarm, BusA1)
                        && route::cellGain(moved, SrcHarm, BusA1) == 0.5f && !route::cellOn(moved, SrcHarm, BusA1) && !route::cellOn(moved, SrcMr, BusA1);
        report("routing settings: the harmony track on A1 follows an \"MR 듣기\" changed under the old keys, keeps its own level otherwise", ok,
               "kept=" + juce::String(route::cellGain(kept, SrcHarm, BusA1)) + " moved=" + juce::String(route::cellGain(moved, SrcHarm, BusA1)));
    }
    {   // the voice on an A bus is limited to 0 dB as in the UI (only B1 goes to +6 dB)
        AppSettings a;
        auto v = a.toVar();
        v["routing"]["cells"]["voice"]["A2"].getDynamicObject()->setProperty("gain", 2.0);
        v["routing"]["cells"]["voice"]["B1"].getDynamicObject()->setProperty("gain", 2.0);
        const auto b = AppSettings::fromVar(juce::JSON::parse(juce::JSON::toString(v)));
        route::setCellGain(a, SrcVoice, BusA2, 2.0f);
        report("routing settings: voice on an A bus limited to 0 dB (file and setter), B1 keeps its +6 dB",
               route::cellGain(b, SrcVoice, BusA2) == 1.0f && route::cellGain(a, SrcVoice, BusA2) == 1.0f && route::cellMaxGain(SrcVoice, BusB1) > 1.99f,
               "from file=" + juce::String(route::cellGain(b, SrcVoice, BusA2)) + " setter=" + juce::String(route::cellGain(a, SrcVoice, BusA2)));
    }
}

// ------------------------------------------------------------------ R9. switching cells and mutes makes no click
static void testRoutingClickFree()
{
    const double sr = 48000.0;
    const int block = 480;
    const double hz = 1000.0;
    const auto mrF = writeSineWav(rt::tempFile("singmode_rt_click.wav"), sr, hz, 0.3f, 6.0);
    AppSettings s;
    route::setCellOn(s, SrcVoice, BusB1, false);
    route::setCellOn(s, SrcHarm, BusB1, false);
    route::setCellOn(s, SrcProg, BusB1, false);
    route::setCellOn(s, SrcVoice, BusA1, false);
    SingEngine e(false);
    e.applySettings(s);
    e.prepare(sr, block);
    e.mr().load(mrF);
    e.mr().service();
    e.mr().play();
    e.busBridge(BusA1).configure(sr, sr, 1024);
    e.setBusActive(BusA1, true);
    std::vector<float> l((size_t) block), r((size_t) block), a((size_t) block), a2((size_t) block);
    double maxStepB1 = 0.0, maxStepA1 = 0.0, refB1 = 0.0, refA1 = 0.0;
    float lastB1 = 0.0f, lastA1 = 0.0f;
    int toggles = 0;
    for (int blk = 0; blk < (int) (4.0 * sr / block); ++blk) {
        if (blk >= 100 && blk % 25 == 0) {   // every 0.25 s from 1 s on: a cell, a row or a mute
            switch (toggles++ % 4) {
                case 0: route::setCellOn(s, SrcMr, BusB1, !route::cellOn(s, SrcMr, BusB1)); break;
                case 1: route::setMrRowOn(s, BusA1, !route::mrRowOn(s, BusA1)); break;
                case 2: route::setBusMute(s, BusB1, !route::busMute(s, BusB1)); break;
                default: route::setBusMute(s, BusA1, !route::busMute(s, BusA1)); break;
            }
            e.applySettings(s);
        }
        e.mr().service();
        e.processBlock(nullptr, l.data(), r.data(), block, blk * block / sr);
        e.busBridge(BusA1).pull(a.data(), a2.data(), block);
        // 0.6 .. 1 s: the steady sine (A1 has faded in) gives the largest step a clean signal makes
        double& stepB1 = blk < 100 ? refB1 : maxStepB1;
        double& stepA1 = blk < 100 ? refA1 : maxStepA1;
        for (int i = 0; i < block; ++i) {
            if (blk >= 60) {
                stepB1 = juce::jmax(stepB1, (double) std::fabs(l[(size_t) i] - lastB1));
                stepA1 = juce::jmax(stepA1, (double) std::fabs(a[(size_t) i] - lastA1));
            }
            lastB1 = l[(size_t) i];
            lastA1 = a[(size_t) i];
        }
    }
    // a steady sine's largest sample step is amplitude * 2 pi f / sr (about 0.03 on B1); a hard switch
    // would jump by up to the amplitude (about 0.24 on B1, 0.075 on A1)
    const double limB1 = refB1 * 1.02 + 0.001, limA1 = refA1 * 1.02 + 0.001;
    report("routing: switching cells, the MR row and bus mutes is click-free (20 ms ramps, 12 switches)",
           toggles >= 12 && refB1 > 0.01 && refA1 > 0.003 && maxStepB1 <= limB1 && maxStepA1 <= limA1,
           "largest step B1=" + juce::String(maxStepB1, 5) + " (limit " + juce::String(limB1, 5) + ") A1=" + juce::String(maxStepA1, 5) + " (limit "
               + juce::String(limA1, 5) + ")");
}

static void testRouting()
{
    testRoutingBitExact();
    testRoutingA1Level();
    testRoutingSettings();
    testRoutingCellGains();
    testRoutingDeviceRules();
    testRoutingDevicePicker();
    testRoutingDefaultsAndLoad();
    testRoutingClickFree();
    testDriftBridge();
}
