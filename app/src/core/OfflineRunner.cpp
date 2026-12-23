#include "core/OfflineRunner.h"

#include "core/AudioIO.h"
#include "core/SingEngine.h"
#include "core/Songs.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <map>

namespace sm {

juce::String listDevicesText()
{
    juce::String out;
    std::unique_ptr<juce::AudioIODeviceType> t(
        juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
    if (t == nullptr) return "WASAPI unavailable\n";
    t->scanForDevices();

    const auto ins = t->getDeviceNames(true);
    const auto outs = t->getDeviceNames(false);
    out << "[input]\n";
    for (auto& n : ins) out << n << (AudioIO::isCableOutput(n) ? "   <- virtual cable (capture)" : "") << "\n";
    out << "[output]\n";
    for (auto& n : outs) out << n << (AudioIO::isCableInput(n) ? "   <- virtual cable (send)" : "") << "\n";

    bool cable = false;
    for (auto& n : outs) cable = cable || AudioIO::isCableInput(n);
    out << "[cable] " << (cable ? "found" : "missing") << "\n";
    return out;
}

static juce::String argAfter(const juce::StringArray& a, const juce::String& key)
{
    const int i = a.indexOf(key);
    return (i >= 0 && i + 1 < a.size()) ? a[i + 1] : juce::String();
}

int runSelftest(const juce::StringArray& args, juce::String& report)
{
    // positional: the two arguments after --selftest
    const int at = args.indexOf("--selftest");
    if (at < 0 || at + 2 >= args.size()) {
        report = "usage: SingMode --selftest <in.wav> <out.wav> [--mode sing|talk] [--mr <mr.wav>]\n";
        return 2;
    }
    const juce::File inFile = juce::File::getCurrentWorkingDirectory().getChildFile(args[at + 1].unquoted());
    const juce::File outFile = juce::File::getCurrentWorkingDirectory().getChildFile(args[at + 2].unquoted());
    const auto modeArg = argAfter(args, "--mode").toLowerCase();
    const auto mrArg = argAfter(args, "--mr").unquoted();
    const Mode mode = modeArg == "talk" ? Mode::Talk : Mode::Sing;

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(inFile));
    if (reader == nullptr) {
        report = "cannot read input: " + inFile.getFullPathName() + "\n";
        return 3;
    }
    const double sr = reader->sampleRate;
    const int total = (int) reader->lengthInSamples;
    juce::AudioBuffer<float> in((int) juce::jmax(1u, reader->numChannels), total);
    reader->read(&in, 0, total, 0, true, true);

    SingEngine engine(false);  // MR decoded on this thread
    AppSettings s;
    // optional overrides for measurements: --reverb 0..100, --retune 0..400 ms, --transpose -12..12
    if (args.contains("--reverb")) s.reverb = juce::jlimit(0.0f, 1.0f, argAfter(args, "--reverb").getFloatValue() / 100.0f);
    if (args.contains("--retune")) s.tune.retuneSpeed = juce::jlimit(0.0f, 400.0f, argAfter(args, "--retune").getFloatValue());
    if (args.contains("--transpose")) s.tune.transpose = juce::jlimit(-12, 12, argAfter(args, "--transpose").getIntValue());
    // phase 2: --key 0..11 --scale major|minor|chromatic --throat 0.5..2 --formant off
    //          --harmony "deg:levelDb:pan[,deg:levelDb:pan]" (empty voice = off) --harmony-track <wav> (with --mr)
    //          --seek "atSec:toSec" (seek the MR + harmony track once while running)
    if (args.contains("--key") || args.contains("--scale")) {
        if (args.contains("--key")) s.tune.key = juce::jlimit(0, 11, argAfter(args, "--key").getIntValue());
        const auto sc = argAfter(args, "--scale").toLowerCase();
        if (sc == "minor") s.tune.scale = singdsp::Scale::Minor;
        else if (sc == "chromatic") s.tune.scale = singdsp::Scale::Chromatic;
        else if (sc == "major") s.tune.scale = singdsp::Scale::Major;
        singdsp::applyScale(s.tune);
    }
    // phase 4: --key-shift -6..6 (with --mr): the MR and harmony track move like a song's 키 조절, and the
    //          auto-tune / harmony key follows (key + shift), unless the scale is chromatic
    //          --key-shift-at "1.0:+2[,3.5:-1]": change it while playing; the auto-tune key follows when the moved
    //          MR comes out (as the app does), and the report gives both times
    const int keyShift = args.contains("--key-shift") ? Song::clampKeyShift(argAfter(args, "--key-shift").getIntValue()) : 0;
    const int baseKey = s.tune.key;
    auto followKey = [&s, baseKey](int shift) {
        if (s.tune.scale == singdsp::Scale::Chromatic) return;
        s.tune.key = Song::effectiveKey(baseKey, shift);
        singdsp::applyScale(s.tune);
    };
    followKey(keyShift);
    struct KeyEvent { double at; int shift; };
    std::vector<KeyEvent> keyEvents;
    for (auto& part : juce::StringArray::fromTokens(argAfter(args, "--key-shift-at").unquoted(), ",", ""))
        if (part.containsChar(':'))
            keyEvents.push_back({ part.upToFirstOccurrenceOf(":", false, false).getDoubleValue(),
                                  Song::clampKeyShift(part.fromFirstOccurrenceOf(":", false, false).trim().getIntValue()) });
    if (args.contains("--throat")) s.tune.throat = juce::jlimit(0.5f, 2.0f, argAfter(args, "--throat").getFloatValue());
    if (argAfter(args, "--formant").toLowerCase() == "off") s.tune.formant = false;
    if (args.contains("--harmony")) {
        const auto parts = juce::StringArray::fromTokens(argAfter(args, "--harmony"), ",", "");
        s.harmony = true;
        for (int v = 0; v < 2; ++v) {
            auto& hv = s.harmonyVoices[(size_t) v];
            const auto f = juce::StringArray::fromTokens(parts[v], ":", "");
            hv.enabled = f.size() >= 3;
            if (!hv.enabled) continue;
            hv.degrees = f[0].getIntValue();
            hv.levelDb = f[1].getFloatValue();
            hv.pan = juce::jlimit(-1.0f, 1.0f, f[2].getFloatValue());
        }
    }
    // phase 3: --mic-gain dB --voice-vol dB, --record <folder> [--stems off] [--song "name"]
    //          (records like the app, paced so nothing is dropped), --switch sec (toggle the mode once)
    if (args.contains("--mic-gain")) s.micGainDb = juce::jlimit(-24.0f, 12.0f, argAfter(args, "--mic-gain").getFloatValue());
    if (args.contains("--gate")) s.gateThresholdDb = juce::jlimit(-90.0f, 0.0f, argAfter(args, "--gate").getFloatValue());   // -90 = off
    if (args.contains("--voice-vol")) s.voiceVolumeDb = juce::jlimit(-24.0f, 6.0f, argAfter(args, "--voice-vol").getFloatValue());
    // voice changer: --voice <preset id> (original, or an id of dsp/tools/voice_presets.h: female male child giant
    //                helium robot monster alien phone radio megaphone cave),
    //                --voice-pitch semitones on top of the preset, --voice-throat 0.5..2 (굵기 ratio x the preset's throat)
    if (args.contains("--voice")) {
        const auto id = argAfter(args, "--voice").trim().toLowerCase();
        if (voicePresetIndex(id) == 0 && id != "original") {
            report = "unknown --voice preset: " + id + "\n";
            return 2;
        }
        s.voicePreset = id;
        s.voiceHigh = args.contains("--voice-high");   // 내 목소리 높은 편 (default 낮은 편)
        VoiceAdjust a;
        if (args.contains("--voice-pitch")) a.pitch = juce::jlimit(-12, 12, argAfter(args, "--voice-pitch").getIntValue());
        if (args.contains("--voice-throat")) a.throatScale = juce::jlimit(0.5f, 2.0f, argAfter(args, "--voice-throat").getFloatValue());
        if (!a.isDefault()) s.voiceAdjust[id] = a;
    }
    // --voice-at "1.5:robot,3:original,4:female@0.6": change the voice changer (and its 굵기 ratio after @)
    // at those times, as the list / 조절 window would (settings handed to the engine mid-stream)
    struct VoiceEvent { int at; juce::String id; float throatScale; };
    std::vector<VoiceEvent> voiceEvents;
    for (auto& part : juce::StringArray::fromTokens(argAfter(args, "--voice-at").unquoted(), ",", "")) {
        const auto when = part.upToFirstOccurrenceOf(":", false, false), what = part.fromFirstOccurrenceOf(":", false, false);
        const auto id = what.upToFirstOccurrenceOf("@", false, false).trim().toLowerCase();
        if (voicePresetIndex(id) == 0 && id != "original") {
            report = "unknown --voice-at preset: " + id + "\n";
            return 2;
        }
        const float ts = what.containsChar('@') ? juce::jlimit(0.5f, 2.0f, what.fromFirstOccurrenceOf("@", false, false).getFloatValue()) : 1.0f;
        voiceEvents.push_back({ (int) (when.getDoubleValue() * reader->sampleRate), id, ts });
    }
    const auto recArg = argAfter(args, "--record").unquoted();
    const int switchAt = args.contains("--switch") ? (int) (argAfter(args, "--switch").getDoubleValue() * reader->sampleRate) : -1;
    const auto harmTrackArg = argAfter(args, "--harmony-track").unquoted();
    const auto seekArg = juce::StringArray::fromTokens(argAfter(args, "--seek"), ":", "");
    const int seekAt = seekArg.size() == 2 ? (int) (seekArg[0].getDoubleValue() * reader->sampleRate) : -1;
    engine.applySettings(s);
    const int block = 256;
    engine.prepare(sr, block);
    engine.setMode(mode);
    engine.prepare(sr, block);  // start directly in the requested mode (no fade from talk)

    auto& mr = engine.mr();
    std::unique_ptr<MrPlayer> side;
    std::vector<float> sideL, sideR;
    struct SideSwap { double at; int from, to; };
    std::vector<SideSwap> sideSwaps;
    juce::File sideFile;
    if (mrArg.isNotEmpty()) {
        const juce::File mrFile = juce::File::getCurrentWorkingDirectory().getChildFile(mrArg);
        const juce::File harmFile = harmTrackArg.isNotEmpty() ? juce::File::getCurrentWorkingDirectory().getChildFile(harmTrackArg) : juce::File();
        mr.setKeyShift(keyShift);
        mr.load(mrFile, harmFile);
        mr.service();   // offline: opens the files and, with a key shift, makes the moved copy right here
        if (keyShift != 0 && mr.keyShiftPlaying() != keyShift) {
            report = mr.keyRefused() ? "MR too long for --key-shift (over 10 min)\n" : "cannot key-shift the MR\n";
            return 4;
        }
        if (harmTrackArg.isNotEmpty() && !mr.hasHarmony()) {
            report = "cannot read harmony track: " + harmFile.getFullPathName() + "\n";
            return 4;
        }
        if (!mr.isLoaded()) {
            report = "cannot read MR: " + mrFile.getFullPathName() + "\n";
            return 4;
        }
        mr.play();
        if (!keyEvents.empty()) {   // the MR alone, on the same schedule: the swap is measured on it (no voice in it)
            sideFile = mrFile;
            side = std::make_unique<MrPlayer>(false);
            side->setOutputRate(sr);
            side->setKeyShift(keyShift);
            side->load(mrFile);
            side->service();
            side->play();
            sideL.assign((size_t) total, 0.0f);
            sideR.assign((size_t) total, 0.0f);
        }
    }

    Recorder rec(engine.recordTap());
    if (recArg.isNotEmpty()) {
        const auto err = rec.start(juce::File::getCurrentWorkingDirectory().getChildFile(recArg), argAfter(args, "--song").unquoted(),
                                   argAfter(args, "--stems").toLowerCase() != "off", sr);
        if (err.isNotEmpty()) {
            report = "cannot record: " + err + "\n";
            return 6;
        }
    }

    juce::AudioBuffer<float> out(2, total);
    out.clear();
    juce::String keyLog;
    int tunedShift = keyShift;
    int voicedBlocks = 0, meterTarget = -1;
    double corrSum = 0.0;
    for (int pos = 0; pos < total; pos += block) {
        const int n = juce::jmin(block, total - pos);
        if (switchAt >= 0 && pos <= switchAt && switchAt < pos + block)
            engine.setMode(mode == Mode::Sing ? Mode::Talk : Mode::Sing);
        for (auto& ev : voiceEvents)
            if (pos <= ev.at && ev.at < pos + block) {
                s.voicePreset = ev.id;
                VoiceAdjust a = s.voiceAdjustFor(ev.id);
                a.throatScale = ev.throatScale;
                if (a.isDefault()) s.voiceAdjust.erase(ev.id);
                else s.voiceAdjust[ev.id] = a;
                engine.applySettings(s);
            }
        // offline runs much faster than real time: let the writer keep up (never in the app)
        while (rec.isRecording() && engine.recordTap().queued() > engine.recordTap().capacity() / 2) juce::Thread::sleep(1);
        if (seekAt >= 0 && pos <= seekAt && seekAt < pos + block) {
            mr.seekSeconds(seekArg[1].getDoubleValue());
            for (int k = 0; k < 8; ++k) mr.service();   // offline: let the decoder refill at once
        }
        for (auto& ev : keyEvents)
            if (pos <= (int) (ev.at * sr) && (int) (ev.at * sr) < pos + block) {
                mr.setKeyShift(ev.shift);
                if (side) side->setKeyShift(ev.shift);
                keyLog << " keyAsk@" << juce::String(ev.at, 3) << "=" << ev.shift;
            }
        if (side) {
            const int before = side->keyShiftHeard();
            side->service();
            side->read(sideL.data() + pos, sideR.data() + pos, n);
            if (side->keyShiftHeard() != before) sideSwaps.push_back({ side->keyHeardAtSeconds(), before, side->keyShiftHeard() });
        }
        mr.service();
        engine.processBlock(in.getReadPointer(0, pos), out.getWritePointer(0, pos), out.getWritePointer(1, pos), n,
                            (double) pos / sr);
        if (mr.isLoaded() && mr.keyShiftHeard() != tunedShift) {   // the moved MR came out in this block
            tunedShift = mr.keyShiftHeard();
            followKey(tunedShift);
            engine.applySettings(s);
            const double mrAt = mr.keyHeardAtSeconds(), tuneAt = (double) (pos + n) / sr;
            keyLog << " mrKey@" << juce::String(mrAt, 4) << "=" << tunedShift << " tuneKey@" << juce::String(tuneAt, 4) << "=" << s.tune.key
                   << " diffMs=" << juce::String((tuneAt - mrAt) * 1000.0, 1);
        }
        const auto m = engine.tuneMeter();
        if (m.voiced && pos > total / 4 && pos < 3 * total / 4) {
            ++voicedBlocks;
            meterTarget = m.targetMidi;
            corrSum += m.correctionCents;
        }
    }

    // the swap on the MR alone, against the same MR played whole in the old key and in the new key (same
    // timeline): over the 40 ms fade, the level against what an equal-power fade of the two gives (the
    // power of each weighted by cos^2 / sin^2), the largest sample step and the peak against the larger of
    // the two keys' own, and a click check: the step right at the fade's first and last sample against the
    // largest step of the two keys within 200 ms around (pass: +-2 dB, step <= 1.5x, peak <= 1.45x, click <= 1.5x)
    std::map<int, std::pair<std::vector<float>, std::vector<float>>> keyed;
    auto alone = [&](int k) -> const std::pair<std::vector<float>, std::vector<float>>& {
        auto it = keyed.find(k);
        if (it != keyed.end()) return it->second;
        MrPlayer one(false);
        one.setOutputRate(sr);
        one.setKeyShift(k);
        one.load(sideFile);
        one.service();   // offline: the copy in key k is made right here
        one.play();
        std::vector<float> l((size_t) total, 0.0f), r((size_t) total, 0.0f);
        for (int pos = 0; pos < total; pos += block) {
            one.service();
            one.read(l.data() + pos, r.data() + pos, juce::jmin(block, total - pos));
        }
        return keyed[k] = { std::move(l), std::move(r) };
    };
    for (const auto& swp : sideSwaps) {
        const int sw = (int) std::lround(swp.at * sr), xf = (int) std::lround(0.040 * sr);
        const int around = (int) std::lround(0.200 * sr);
        if (sw - around < 1 || sw + xf + around > total) continue;
        const auto& o = alone(swp.from);
        const auto& nw = alone(swp.to);
        auto smp = [](const std::vector<float>& v, int i) { return (double) v[(size_t) i]; };
        double pMix = 0.0, pWant = 0.0, pkMix = 0.0, pkRef = 0.0, jMix = 0.0, jRef = 0.0, jAround = 0.0;
        for (int i = sw; i < sw + xf; ++i) {
            const double th = juce::MathConstants<double>::halfPi * (double) (i - sw + 1) / (double) (xf + 1);
            const double c2 = std::cos(th) * std::cos(th), s2 = std::sin(th) * std::sin(th);
            pMix += smp(sideL, i) * smp(sideL, i) + smp(sideR, i) * smp(sideR, i);
            pWant += c2 * (smp(o.first, i) * smp(o.first, i) + smp(o.second, i) * smp(o.second, i))
                     + s2 * (smp(nw.first, i) * smp(nw.first, i) + smp(nw.second, i) * smp(nw.second, i));
            pkMix = juce::jmax(pkMix, std::abs(smp(sideL, i)), std::abs(smp(sideR, i)));
            pkRef = juce::jmax(pkRef, std::abs(smp(o.first, i)), std::abs(smp(o.second, i)));
            pkRef = juce::jmax(pkRef, std::abs(smp(nw.first, i)), std::abs(smp(nw.second, i)));
            if (i > sw) {
                jMix = juce::jmax(jMix, std::abs(smp(sideL, i) - smp(sideL, i - 1)), std::abs(smp(sideR, i) - smp(sideR, i - 1)));
                jRef = juce::jmax(jRef, std::abs(smp(o.first, i) - smp(o.first, i - 1)), std::abs(smp(o.second, i) - smp(o.second, i - 1)));
                jRef = juce::jmax(jRef, std::abs(smp(nw.first, i) - smp(nw.first, i - 1)), std::abs(smp(nw.second, i) - smp(nw.second, i - 1)));
            }
        }
        for (int i = sw - around; i < sw + xf + around; ++i) {
            jAround = juce::jmax(jAround, std::abs(smp(o.first, i) - smp(o.first, i - 1)), std::abs(smp(o.second, i) - smp(o.second, i - 1)));
            jAround = juce::jmax(jAround, std::abs(smp(nw.first, i) - smp(nw.first, i - 1)), std::abs(smp(nw.second, i) - smp(nw.second, i - 1)));
        }
        auto edge = [&](int i) { return juce::jmax(std::abs(smp(sideL, i) - smp(sideL, i - 1)), std::abs(smp(sideR, i) - smp(sideR, i - 1))); };
        const double levelDb = 10.0 * std::log10(juce::jmax(1.0e-20, pMix) / juce::jmax(1.0e-20, pWant));
        const double jumpRatio = jMix / juce::jmax(1.0e-9, jRef), peakRatio = pkMix / juce::jmax(1.0e-9, pkRef);
        const double clickRatio = juce::jmax(edge(sw), edge(sw + xf)) / juce::jmax(1.0e-9, jAround);
        const bool inRange = std::abs(levelDb) <= 2.0 && jumpRatio <= 1.5 && peakRatio <= 1.45 && clickRatio <= 1.5;
        keyLog << " swap@" << juce::String(swp.at, 4) << "[" << swp.from << "->" << swp.to << ": 40ms level vs equal-power "
               << juce::String(levelDb, 2) << " dB, jumpRatio " << juce::String(jumpRatio, 3) << ", peakRatio " << juce::String(peakRatio, 3)
               << ", clickRatio " << juce::String(clickRatio, 3) << (inRange ? ", in range]" : ", OUT OF RANGE]");
    }    juce::String recReport;
    if (rec.isRecording()) {
        rec.stop();
        recReport << " record=" << rec.folder().getFullPathName() << " recFrames=" << rec.framesWritten()
                  << " recDropped=" << rec.droppedFrames();
    }

    int nan = 0;
    float peak = 0.0f;
    double sumSq = 0.0;
    for (int c = 0; c < 2; ++c) {
        const float* d = out.getReadPointer(c);
        for (int i = 0; i < total; ++i) {
            if (!std::isfinite(d[i])) { ++nan; continue; }
            peak = juce::jmax(peak, std::fabs(d[i]));
            sumSq += (double) d[i] * d[i];
        }
    }
    const double rms = total > 0 ? std::sqrt(sumSq / (2.0 * total)) : 0.0;

    outFile.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os(outFile.createOutputStream().release());
    if (os == nullptr) {
        report = "cannot write: " + outFile.getFullPathName() + "\n";
        return 5;
    }
    auto writer = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}
                                              .withSampleRate(sr)
                                              .withNumChannels(2)
                                              .withBitsPerSample(24));
    if (writer == nullptr) {
        report = "cannot create wav writer\n";
        return 5;
    }
    writer->writeFromAudioSampleBuffer(out, 0, total);
    writer.reset();

    report << "selftest ok=" << (nan == 0 && engine.nonFiniteCount() == 0 ? "1" : "0")
           << " mode=" << (mode == Mode::Sing ? "sing" : "talk")
           << " dsp=" << singdsp::version()
           << " rate=" << sr << " frames=" << total
           << " peak=" << juce::String(peak, 4) << " rms=" << juce::String(rms, 5)
           << " nan=" << nan << " latencySamples=" << engine.latencySamples()
           << " reverb=" << juce::roundToInt(s.reverb * 100.0f) << " retune=" << s.tune.retuneSpeed
           << " transpose=" << s.tune.transpose
           << " voice=" << s.voicePreset << " voiceLatencySamples=" << engine.voiceLatencySamples()
           << " meterVoiced=" << voicedBlocks << " meterTarget=" << meterTarget
           << " meterCorrection=" << juce::String(voicedBlocks > 0 ? corrSum / voicedBlocks : 0.0, 2)
           << " mr=" << (mrArg.isNotEmpty() ? "1" : "0") << " mrUnderruns=" << mr.underruns()
           << " keyShift=" << mr.keyShiftPlaying() << " key=" << s.tune.key << keyLog
           << recReport << " out=" << outFile.getFullPathName() << "\n";
    return (nan == 0 && engine.nonFiniteCount() == 0) ? 0 : 1;
}

}  // namespace sm
