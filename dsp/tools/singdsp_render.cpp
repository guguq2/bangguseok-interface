// singdsp_render - offline WAV processing with the singdsp core (for listening without the app).
//
//   singdsp_render in.wav out.wav [options]
//     --key C|C#|Db|...|B      --scale chromatic|major|minor     --notes C,D,E (overrides scale)
//     --retune ms (0..400)     --humanize 0..100   --flex 0..100   --vibrato -12..12
//     --transpose -12..12      --detune Hz (440)   --voice soprano|alto|tenor|low|instrument
//     --tracking 0..100        --bypass
//     --gate                   (noise gate before tuning, defaults below)
//     --gate-threshold dB (-45) --gate-attack ms (2) --gate-hold ms (120) --gate-release ms (150) --gate-range dB (-60)
//     --formant on|off (on)    --throat 0.5..2.0 (1.0)
//     --harmony "+2,+4"        (up to two harmony voices in scale steps; semitones with --scale chromatic)
//     --harmony-level dB (-9)  --harmony-delay ms (12)  --harmony-detune cents (6)  --harmony-retune ms (40)
//     --block N (480)          --bits 16|24|32f (24)   --keep-latency (do not remove the processing delay)
//   voice changer:
//     --snap on|off (on)       off = no scale pull, only transpose / formant / throat
//     --preset id              female|male|child|giant|helium|robot|phone|radio|cave|megaphone|monster|alien
//     --speaker male|female (male)   which preset variant (the speaker's own voice range)
//     colour (VoiceColor after the tuner; any of these turns it on, applied after --preset):
//     --lowcut Hz  --highcut Hz  --drive 0..1  --ring Hz  --ring-mix 0..1  --tremolo Hz  --tremolo-depth 0..1
//     --echo ms (0..500)  --echo-feedback 0..0.9  --echo-mix 0..1  --out-gain dB
//   backing track:
//     --music-shift -12..12    key change of the whole file (MusicShifter); keeps mono/stereo, the
//                              same length and tempo; every voice option is ignored
//     --music-tune k=v,...     development knobs of the shifter (see src/music_tuning.h); the
//                              environment variable SINGDSP_MUSIC_TUNE is read the same way
// Input: PCM 16/24/32 or float WAV, any channel count (mixed to mono, except --music-shift).
// Output: mono WAV; stereo (corrected lead in the centre + harmony voices) when --harmony is given.

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS  // getenv: read once at start-up, single thread
#endif
#include "singdsp/singdsp.h"
#include "music_tuning.h"
#include "voice_presets.h"
#include "wav_io.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace singdsp;

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage: singdsp_render in.wav out.wav [--key C] [--scale chromatic|major|minor] [--notes C,E,G]\n"
                 "       [--retune ms] [--humanize 0-100] [--flex 0-100] [--vibrato -12..12] [--transpose -12..12]\n"
                 "       [--detune 440] [--voice soprano|alto|tenor|low|instrument] [--tracking 0-100] [--bypass]\n"
                 "       [--gate] [--gate-threshold dB] [--gate-attack ms] [--gate-hold ms] [--gate-release ms]\n"
                 "       [--gate-range dB] [--formant on|off] [--throat 1.0] [--harmony +2,+4] [--harmony-level -9]\n"
                 "       [--harmony-delay 12] [--harmony-detune 6] [--harmony-retune 40]\n"
                 "       [--block N] [--bits 16|24|32f] [--keep-latency]\n"
                 "       [--snap on|off] [--preset female|male|child|giant|helium|robot|phone|radio|cave|megaphone|\n"
                 "        monster|alien] [--speaker male|female] [--lowcut Hz] [--highcut Hz] [--drive 0-1]\n"
                 "       [--ring Hz] [--ring-mix 0-1] [--tremolo Hz] [--tremolo-depth 0-1] [--echo ms]\n"
                 "       [--echo-feedback 0-0.9] [--echo-mix 0-1] [--out-gain dB]\n"
                 "   or: singdsp_render in.wav out.wav --music-shift -12..12 [--block N] [--bits 16|24|32f] [--keep-latency]\n");
}

int noteIndex(std::string s) {
    static const char* sharp[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char* flat[12] = {"C", "DB", "D", "EB", "E", "F", "GB", "G", "AB", "A", "BB", "B"};
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (int i = 0; i < 12; ++i)
        if (s == sharp[i] || s == flat[i]) return i;
    return -1;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

constexpr int kNoMusicShift = -1000;

// --music-shift: key change of a whole mix (mono or stereo kept; more channels use the first two).
int runMusicShift(const std::filesystem::path& inPath, const std::filesystem::path& outPath, int semitones, int block,
                  bool keepLatency, singdsp_wav::SampleFormat fmt) {
    singdsp_wav::MonoAudio in;
    std::string err;
    if (!singdsp_wav::readMono(inPath, in, err, true)) {
        std::fprintf(stderr, "read failed: %s\n", err.c_str());
        return 1;
    }
    const int srcCh = in.sourceChannels;
    const int ch = srcCh >= 2 ? 2 : 1;
    const size_t frames = in.samples.size();
    MusicShifter ms;
    ms.prepare(in.sampleRate, ch, block);
    ms.setSemitones(semitones);
    const int L = ms.latencySamples();
    const size_t total = frames + static_cast<size_t>(L);  // latency of silence flushes the tail
    std::vector<float> src[2], dst[2];
    for (int c = 0; c < ch; ++c) {
        src[c].assign(total, 0.0f);
        dst[c].assign(total, 0.0f);
        for (size_t i = 0; i < frames; ++i) src[c][i] = in.interleaved[i * static_cast<size_t>(srcCh) + static_cast<size_t>(c)];
    }
    auto t0 = std::chrono::steady_clock::now();
    for (size_t pos = 0; pos < total; pos += static_cast<size_t>(block)) {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), total - pos));
        const float* ip[2] = {src[0].data() + pos, ch > 1 ? src[1].data() + pos : nullptr};
        float* op[2] = {dst[0].data() + pos, ch > 1 ? dst[1].data() + pos : nullptr};
        ms.process(ip, op, n);
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const size_t first = keepLatency ? 0 : static_cast<size_t>(L);
    const size_t outFrames = keepLatency ? total : frames;
    std::vector<float> outBuf(outFrames * static_cast<size_t>(ch));
    for (size_t i = 0; i < outFrames; ++i)
        for (int c = 0; c < ch; ++c) outBuf[i * static_cast<size_t>(ch) + static_cast<size_t>(c)] = dst[c][first + i];
    if (!singdsp_wav::writeInterleaved(outPath, outBuf, ch, in.sampleRate, fmt, err)) {
        std::fprintf(stderr, "write failed: %s\n", err.c_str());
        return 1;
    }
    const double dur = static_cast<double>(frames) / in.sampleRate;
    std::printf("%s: music shift %+d semitones, %.2f s, %.0f Hz, %d ch, latency %d samples (%.2f ms, %s), %.2f s (%.0fx realtime)\n",
                version(), semitones, dur, in.sampleRate, ch, L, 1000.0 * L / in.sampleRate, keepLatency ? "kept" : "removed",
                secs, secs > 0 ? dur / secs : 0.0);
    return 0;
}

int run(const std::vector<std::string>& args) {
    if (args.size() < 2) {
        usage();
        return 2;
    }
    std::filesystem::path inPath = std::filesystem::u8path(args[0]);
    std::filesystem::path outPath = std::filesystem::u8path(args[1]);
    TuneParams tp;
    GateParams gp;
    bool useGate = false, keepLatency = false;
    int block = 480;
    std::string notes, harmony;
    HarmonyParams hp;
    singdsp_wav::SampleFormat fmt = singdsp_wav::SampleFormat::Int24;
    std::string presetId, speaker = "male";
    int snapOpt = -1;  // -1 = not given
    int musicShift = kNoMusicShift;
    if (const char* tune = std::getenv("SINGDSP_MUSIC_TUNE")) detail::setMusicTuning(tune);
    // colour options are collected first and applied on top of the preset afterwards
    ColorParams cp;
    std::vector<std::pair<std::string, float>> colorOpts;

    for (size_t i = 2; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto val = [&]() -> std::string {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return args[++i];
        };
        auto num = [&]() { return static_cast<float>(std::atof(val().c_str())); };
        if (a == "--key") {
            tp.key = noteIndex(val());
            if (tp.key < 0) {
                std::fprintf(stderr, "bad key\n");
                return 2;
            }
        } else if (a == "--scale") {
            std::string s = lower(val());
            tp.scale = s == "major" ? Scale::Major : s == "minor" ? Scale::Minor : Scale::Chromatic;
        } else if (a == "--notes") notes = val();
        else if (a == "--retune") tp.retuneSpeed = num();
        else if (a == "--humanize") tp.humanize = num();
        else if (a == "--flex") tp.flexTune = num();
        else if (a == "--vibrato") tp.naturalVibrato = num();
        else if (a == "--transpose") tp.transpose = static_cast<int>(num());
        else if (a == "--detune") tp.detuneHz = num();
        else if (a == "--tracking") tp.tracking = num();
        else if (a == "--bypass") tp.bypass = true;
        else if (a == "--voice") {
            std::string s = lower(val());
            tp.voice = s == "soprano" ? VoiceType::Soprano
                       : s == "low" || s == "lowmale" || s == "bass" ? VoiceType::LowMale
                       : s == "instrument" ? VoiceType::Instrument
                                           : VoiceType::AltoTenor;
        } else if (a == "--gate") useGate = true;
        else if (a == "--gate-threshold") useGate = true, gp.thresholdDb = num();
        else if (a == "--gate-attack") useGate = true, gp.attackMs = num();
        else if (a == "--gate-hold") useGate = true, gp.holdMs = num();
        else if (a == "--gate-release") useGate = true, gp.releaseMs = num();
        else if (a == "--gate-range") useGate = true, gp.rangeDb = num();
        else if (a == "--block") block = std::max(1, static_cast<int>(num()));
        else if (a == "--bits") {
            std::string b = lower(val());
            fmt = b == "16" ? singdsp_wav::SampleFormat::Int16
                  : b == "32f" || b == "32" || b == "float" ? singdsp_wav::SampleFormat::Float32
                                                            : singdsp_wav::SampleFormat::Int24;
        } else if (a == "--formant") {
            std::string v = lower(val());
            tp.formant = !(v == "off" || v == "0" || v == "false");
        } else if (a == "--throat") tp.throat = num();
        else if (a == "--harmony") harmony = val();
        else if (a == "--harmony-level") hp.voices[0].levelDb = hp.voices[1].levelDb = num();
        else if (a == "--harmony-delay") hp.delayMs = num();
        else if (a == "--harmony-detune") hp.detuneCents = num();
        else if (a == "--harmony-retune") hp.retuneSpeed = num();
        else if (a == "--keep-latency") keepLatency = true;
        else if (a == "--music-shift") musicShift = static_cast<int>(std::lround(num()));
        else if (a == "--music-tune") detail::setMusicTuning(val().c_str());
        else if (a == "--snap") {
            std::string v = lower(val());
            snapOpt = (v == "off" || v == "0" || v == "false") ? 0 : 1;
        } else if (a == "--preset") presetId = lower(val());
        else if (a == "--speaker") speaker = lower(val());
        else if (a == "--lowcut" || a == "--highcut" || a == "--drive" || a == "--ring" || a == "--ring-mix" ||
                 a == "--tremolo" || a == "--tremolo-depth" || a == "--echo" || a == "--echo-feedback" ||
                 a == "--echo-mix" || a == "--out-gain")
            colorOpts.emplace_back(a, num());
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            usage();
            return 2;
        }
    }
    if (musicShift != kNoMusicShift) return runMusicShift(inPath, outPath, musicShift, block, keepLatency, fmt);
    applyScale(tp);
    if (!notes.empty()) {
        tp.noteEnabled.fill(false);
        size_t start = 0;
        while (start <= notes.size()) {
            size_t comma = notes.find(',', start);
            std::string n = notes.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            int idx = noteIndex(n);
            if (idx < 0) {
                std::fprintf(stderr, "bad note %s\n", n.c_str());
                return 2;
            }
            tp.noteEnabled[static_cast<size_t>(idx)] = true;
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }

    if (!presetId.empty()) {
        const singdsp_presets::Preset* pr = singdsp_presets::find(presetId.c_str());
        if (pr == nullptr) {
            std::fprintf(stderr, "unknown preset %s\n", presetId.c_str());
            usage();
            return 2;
        }
        singdsp_presets::apply(speaker == "female" ? pr->female : pr->male, tp, cp);
    }
    if (snapOpt >= 0) tp.snap = snapOpt == 1;
    for (const auto& [name, x] : colorOpts) {
        cp.bypass = false;
        if (name == "--lowcut") cp.lowCutHz = x;
        else if (name == "--highcut") cp.highCutHz = x;
        else if (name == "--drive") cp.drive = x;
        else if (name == "--ring") cp.ringHz = x;
        else if (name == "--ring-mix") cp.ringMix = x;
        else if (name == "--tremolo") cp.tremoloHz = x;
        else if (name == "--tremolo-depth") cp.tremoloDepth = x;
        else if (name == "--echo") cp.echoMs = x;
        else if (name == "--echo-feedback") cp.echoFeedback = x;
        else if (name == "--echo-mix") cp.echoMix = x;
        else if (name == "--out-gain") cp.outGainDb = x;
    }
    const bool useColor = !cp.bypass;

    int nVoices = 0;
    if (!harmony.empty()) {
        size_t start = 0;
        while (start <= harmony.size() && nVoices < 2) {
            size_t comma = harmony.find(',', start);
            std::string d = harmony.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            HarmonyVoice& hv = hp.voices[static_cast<size_t>(nVoices)];
            hv.enabled = true;
            hv.degrees = std::atoi(d.c_str());  // atoi accepts a leading '+'
            ++nVoices;
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        hp.enabled = nVoices > 0;
        hp.key = tp.key;
        hp.scale = tp.scale;
        hp.voice = tp.voice;
        hp.detuneHz = tp.detuneHz;
        hp.tracking = tp.tracking;
        hp.transpose = tp.transpose;  // voices follow the transposed lead
        hp.formant = true;
        if (nVoices == 2) {
            hp.voices[0].pan = -0.5f;
            hp.voices[1].pan = 0.5f;
        }
    }

    singdsp_wav::MonoAudio in;
    std::string err;
    if (!singdsp_wav::readMono(inPath, in, err)) {
        std::fprintf(stderr, "read failed: %s\n", err.c_str());
        return 1;
    }
    PitchCorrector pc;
    NoiseGate gate;
    Harmonizer hz;
    VoiceColor vc;
    pc.prepare(in.sampleRate, block);
    gate.prepare(in.sampleRate, block);
    hz.prepare(in.sampleRate, block);
    vc.prepare(in.sampleRate, block);
    pc.setParams(tp);
    gate.setParams(gp);
    hz.setParams(hp);
    vc.setParams(cp);
    const int L = pc.latencySamples();
    std::vector<float> buf(in.samples);
    buf.resize(buf.size() + static_cast<size_t>(L), 0.0f);
    std::vector<float> hl(nVoices > 0 ? buf.size() : 0), hr(hl.size());
    auto t0 = std::chrono::steady_clock::now();
    for (size_t pos = 0; pos < buf.size(); pos += static_cast<size_t>(block)) {
        int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), buf.size() - pos));
        if (useGate) gate.process(buf.data() + pos, n);
        if (nVoices > 0) hz.process(buf.data() + pos, hl.data() + pos, hr.data() + pos, n);  // uncorrected voice in
        pc.process(buf.data() + pos, n);
        if (useColor) vc.process(buf.data() + pos, n);  // lead only (zero latency)
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const size_t first = keepLatency ? 0 : static_cast<size_t>(L);
    const size_t frames = in.samples.size();
    bool ok;
    if (nVoices > 0) {
        std::vector<float> st(frames * 2);
        for (size_t i = 0; i < frames; ++i) {
            st[2 * i] = buf[first + i] + hl[first + i];
            st[2 * i + 1] = buf[first + i] + hr[first + i];
        }
        ok = singdsp_wav::writeInterleaved(outPath, st, 2, in.sampleRate, fmt, err);
    } else {
        std::vector<float> out(buf.begin() + static_cast<std::ptrdiff_t>(first),
                               buf.begin() + static_cast<std::ptrdiff_t>(first + frames));
        ok = singdsp_wav::writeMono(outPath, out, in.sampleRate, fmt, err);
    }
    if (!ok) {
        std::fprintf(stderr, "write failed: %s\n", err.c_str());
        return 1;
    }
    double dur = in.samples.size() / in.sampleRate;
    std::printf("%s: %.2f s, %.0f Hz, %d ch -> %s, latency %d samples (%.2f ms, %s), %.0fx realtime\n", version(), dur,
                in.sampleRate, in.sourceChannels, nVoices > 0 ? "stereo (lead + harmony)" : "mono", L, 1000.0 * L / in.sampleRate, keepLatency ? "kept" : "removed",
                secs > 0 ? dur / secs : 0.0);
    return 0;
}

}  // namespace

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// Wide entry point so Korean (non-ANSI) paths survive; arguments are converted to UTF-8.
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        int len = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(len > 0 ? len - 1 : 0), '\0');
        if (len > 1) WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), len, nullptr, nullptr);
        args.push_back(s);
    }
    return run(args);
}
#else
int main(int argc, char** argv) {
    return run(std::vector<std::string>(argv + 1, argv + argc));
}
#endif
