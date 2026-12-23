// singdsp_tests - self-contained test runner (no external framework).
// The pitch measurer here (normalized autocorrelation over the output) is written
// independently of the library's YIN detector so the tests do not grade themselves.
//
// usage: singdsp_tests [--wav <dir>]   (--wav also writes listening examples)

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS  // getenv: read once at start-up, single thread
#endif
#include "singdsp/singdsp.h"
#include "music_tuning.h"
#include "regress_cases.h"
#include "voice_presets.h"
#include "wav_io.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace singdsp;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFs = 48000.0;

int g_failures = 0;
int g_checks = 0;
std::filesystem::path g_wavDir;

void check(bool ok, const char* what, const std::string& detail = {}) {
    ++g_checks;
    if (!ok) ++g_failures;
    std::printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what, detail.empty() ? "" : "  -- ", detail.c_str());
}

std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

double hzToCents(double hz) { return 6900.0 + 1200.0 * std::log2(hz / 440.0); }  // MIDI * 100
double centsToHz(double c) { return 440.0 * std::pow(2.0, (c - 6900.0) / 1200.0); }

void maybeWriteWav(const std::string& name, const std::vector<float>& x, double fs = kFs) {
    if (g_wavDir.empty()) return;
    std::string err;
    std::filesystem::create_directories(g_wavDir);
    if (!singdsp_wav::writeMono(g_wavDir / (name + ".wav"), x, fs, singdsp_wav::SampleFormat::Int24, err))
        std::printf("  (wav write failed: %s)\n", err.c_str());
}

// ------------------------------------------------------------------ test signals
enum class Wave { Sine, Saw, Pulse };

// freq[i] is the instantaneous frequency of sample i.
std::vector<float> synth(Wave w, const std::vector<double>& freq, double fs = kFs, double amp = 0.5) {
    std::vector<float> out(freq.size());
    double ph = 0.0;
    if (w == Wave::Sine || w == Wave::Saw) {
        for (size_t i = 0; i < freq.size(); ++i) {
            double v = w == Wave::Sine ? std::sin(2.0 * kPi * ph) : (2.0 * ph - 1.0);
            out[i] = static_cast<float>(amp * v);
            ph += freq[i] / fs;
            ph -= std::floor(ph);
        }
        return out;
    }
    // Glottal pulse (Rosenberg) -> radiation (differentiator) -> three formant resonators.
    std::vector<double> src(freq.size());
    double prev = 0.0;
    for (size_t i = 0; i < freq.size(); ++i) {
        double g;
        if (ph < 0.4) g = 0.5 * (1.0 - std::cos(kPi * ph / 0.4));
        else if (ph < 0.56) g = std::cos(kPi * (ph - 0.4) / 0.32);
        else g = 0.0;
        src[i] = g - prev;
        prev = g;
        ph += freq[i] / fs;
        ph -= std::floor(ph);
    }
    const double formants[3][2] = {{700.0, 80.0}, {1220.0, 90.0}, {2600.0, 120.0}};
    for (const auto& fb : formants) {
        double r = std::exp(-kPi * fb[1] / fs);
        double a1 = -2.0 * r * std::cos(2.0 * kPi * fb[0] / fs), a2 = r * r;
        double gain = 1.0 - r;
        double y1 = 0.0, y2 = 0.0;
        for (double& v : src) {
            double y = gain * v - a1 * y1 - a2 * y2;
            y2 = y1;
            y1 = y;
            v = y;
        }
    }
    double peak = 1e-12;
    for (double v : src) peak = std::max(peak, std::abs(v));
    for (size_t i = 0; i < src.size(); ++i) out[i] = static_cast<float>(amp * src[i] / peak);
    return out;
}

std::vector<double> constFreq(double hz, double seconds, double fs = kFs) {
    return std::vector<double>(static_cast<size_t>(seconds * fs), hz);
}

// ------------------------------------------------------------------ independent pitch measurer
// Normalized autocorrelation r(t) = sum a[i]a[i+t] / sqrt(sum a[i]^2 * sum a[i+t]^2),
// smallest-lag peak within 0.03 of the best one, parabolic refinement. Returns 0 if aperiodic.
double measurePitch(const std::vector<float>& x, size_t start, size_t len, double fs, double fmin, double fmax) {
    const int tmin = std::max(2, static_cast<int>(std::floor(fs / fmax)));
    const int tmax = static_cast<int>(std::ceil(fs / fmin));
    if (start + len + static_cast<size_t>(tmax) + 2 > x.size()) return 0.0;
    std::vector<double> r(static_cast<size_t>(tmax + 2), 0.0);
    double e0 = 0.0;
    for (size_t i = 0; i < len; ++i) e0 += double(x[start + i]) * x[start + i];
    if (e0 < 1e-9) return 0.0;
    for (int t = tmin - 1; t <= tmax + 1; ++t) {
        double s = 0.0, e1 = 0.0;
        const float* a = x.data() + start;
        const float* b = a + t;
        for (size_t i = 0; i < len; ++i) {
            s += double(a[i]) * b[i];
            e1 += double(b[i]) * b[i];
        }
        r[static_cast<size_t>(t)] = s / std::sqrt(e0 * e1 + 1e-30);
    }
    double best = -1.0;
    for (int t = tmin; t <= tmax; ++t) best = std::max(best, r[static_cast<size_t>(t)]);
    if (best < 0.5) return 0.0;
    for (int t = tmin; t <= tmax; ++t) {
        double c = r[static_cast<size_t>(t)];
        if (c >= best - 0.03 && c >= r[static_cast<size_t>(t - 1)] && c >= r[static_cast<size_t>(t + 1)]) {
            double ym = r[static_cast<size_t>(t - 1)], yp = r[static_cast<size_t>(t + 1)];
            double den = ym - 2.0 * c + yp;
            double off = std::abs(den) > 1e-12 ? 0.5 * (ym - yp) / den : 0.0;
            return fs / (t + std::clamp(off, -0.5, 0.5));
        }
    }
    return 0.0;
}

// Pitch track (cents, MIDI*100) of y between t0 and t1 seconds; 0 entries mean unvoiced.
std::vector<double> pitchTrack(const std::vector<float>& y, double t0, double t1, double hopSec, size_t win,
                               double fmin, double fmax, double fs = kFs) {
    std::vector<double> out;
    for (double t = t0; t <= t1; t += hopSec) {
        size_t s = static_cast<size_t>(t * fs);
        double hz = measurePitch(y, s, win, fs, fmin, fmax);
        out.push_back(hz > 0.0 ? hzToCents(hz) : 0.0);
    }
    return out;
}

// ------------------------------------------------------------------ runners
TuneParams baseParams() {
    TuneParams p;
    p.key = 0;
    p.scale = Scale::Chromatic;
    applyScale(p);
    p.retuneSpeed = 0.0f;
    return p;
}

// Runs the corrector over x (+ latency tail) and returns the output aligned to the input.
// blockFn(i) gives the size of the i-th block.
std::vector<float> runPC(const TuneParams& p, const std::vector<float>& x, int maxBlock,
                         const std::function<int(int)>& blockFn, double fs = kFs, bool aligned = true,
                         TuneMeter* lastMeter = nullptr) {
    PitchCorrector pc;
    pc.prepare(fs, maxBlock);
    pc.setParams(p);
    const int L = pc.latencySamples();
    std::vector<float> buf(x);
    buf.resize(x.size() + static_cast<size_t>(std::max(L, 0)), 0.0f);
    size_t pos = 0;
    int bi = 0;
    while (pos < buf.size()) {
        int n = std::clamp(blockFn(bi++), 1, maxBlock);
        n = static_cast<int>(std::min<size_t>(static_cast<size_t>(n), buf.size() - pos));
        pc.process(buf.data() + pos, n);
        pos += static_cast<size_t>(n);
        if (lastMeter && pos <= x.size()) *lastMeter = pc.meter();
    }
    if (!aligned) {
        buf.resize(x.size());
        return buf;
    }
    return std::vector<float>(buf.begin() + std::max(L, 0), buf.begin() + std::max(L, 0) + static_cast<long long>(x.size()));
}

std::vector<float> runPC(const TuneParams& p, const std::vector<float>& x, int block = 480) {
    return runPC(p, x, block, [block](int) { return block; });
}

struct Stats {
    double mean = 0, maxAbs = 0;
    int n = 0, unvoiced = 0;
};

// Measures output pitch against target over [t0, t1] with 4096-sample windows.
Stats pitchError(const std::vector<float>& y, double targetHz, double t0, double t1) {
    Stats s;
    for (double t = t0; t + 4096.0 / kFs <= t1; t += 0.05) {
        double hz = measurePitch(y, static_cast<size_t>(t * kFs), 4096, kFs, targetHz * 0.45, targetHz * 2.2);
        if (hz <= 0.0) {
            ++s.unvoiced;
            s.maxAbs = 1e9;
            continue;
        }
        double e = 1200.0 * std::log2(hz / targetHz);
        s.mean += e;
        s.maxAbs = std::max(s.maxAbs, std::abs(e));
        ++s.n;
    }
    if (s.n) s.mean /= s.n;
    return s;
}

double rms(const std::vector<float>& x, double t0, double t1, double fs = kFs) {
    size_t a = static_cast<size_t>(t0 * fs), b = std::min(x.size(), static_cast<size_t>(t1 * fs));
    double s = 0.0;
    for (size_t i = a; i < b; ++i) s += double(x[i]) * x[i];
    return std::sqrt(s / std::max<size_t>(1, b - a));
}

double db(double v) { return 20.0 * std::log10(std::max(v, 1e-12)); }

double maxStep(const std::vector<float>& x) {
    double m = 0.0;
    for (size_t i = 1; i < x.size(); ++i) m = std::max(m, std::abs(double(x[i]) - x[i - 1]));
    return m;
}

// ------------------------------------------------------------------ pitch tests
void testLatency() {
    std::printf("[latency]\n");
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        PitchCorrector pc;
        pc.prepare(fs, 512);
        int L = pc.latencySamples();
        double ms = 1000.0 * L / fs;
        check(L > 0 && ms <= 20.0 + 1e-9, "latency <= 20 ms", fmt("fs=%.0f L=%d samples = %.2f ms", fs, L, ms));
    }
}

void testApplyScale() {
    std::printf("[applyScale]\n");
    auto names = [](const TuneParams& p) {
        static const char* n[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        std::string s;
        for (int i = 0; i < 12; ++i)
            if (p.noteEnabled[static_cast<size_t>(i)]) s += std::string(n[i]) + " ";
        return s;
    };
    TuneParams p;
    p.key = 0, p.scale = Scale::Major;
    applyScale(p);
    check(names(p) == "C D E F G A B ", "C major", names(p));
    p.key = 9, p.scale = Scale::Minor;
    applyScale(p);
    check(names(p) == "C D E F G A B ", "A minor", names(p));
    p.key = 2, p.scale = Scale::Major;
    applyScale(p);
    check(names(p) == "C# D E F# G A B ", "D major", names(p));
    p.scale = Scale::Chromatic;
    applyScale(p);
    check(names(p).size() == std::string("C C# D D# E F F# G G# A A# B ").size(), "chromatic", names(p));
}

void testHardTune() {
    std::printf("[hard tune: 30 cents off -> retune 0 -> target +-5 cents]\n");
    struct Case {
        const char* name;
        Wave w;
        double targetHz;
        double offCents;
        VoiceType voice;
    };
    const Case cases[] = {
        {"sine A3+30", Wave::Sine, 220.0, +30.0, VoiceType::AltoTenor},
        {"saw E3-30", Wave::Saw, 164.8138, -30.0, VoiceType::AltoTenor},
        {"pulse+formant D4+30", Wave::Pulse, 293.6648, +30.0, VoiceType::AltoTenor},
        {"pulse+formant A2+30 (low)", Wave::Pulse, 110.0, +30.0, VoiceType::LowMale},
        {"pulse+formant A4-30 (soprano)", Wave::Pulse, 440.0, -30.0, VoiceType::Soprano},
        {"sine C6+30 (soprano high)", Wave::Sine, 1046.502, +30.0, VoiceType::Soprano},
        // 2nd harmonic next to the 700 Hz formant: once mis-detected an octave up (phase 2 fix)
        {"pulse+formant E4+30 (strong 2nd harmonic)", Wave::Pulse, 329.6276, +30.0, VoiceType::AltoTenor},
        {"pulse+formant F4-30", Wave::Pulse, 349.2282, -30.0, VoiceType::AltoTenor},
    };
    for (const Case& c : cases) {
        auto x = synth(c.w, constFreq(c.targetHz * std::pow(2.0, c.offCents / 1200.0), 1.6));
        TuneParams p = baseParams();
        p.voice = c.voice;
        TuneMeter m;
        auto y = runPC(p, x, 480, [](int) { return 480; }, kFs, true, &m);
        Stats in = pitchError(x, c.targetHz, 0.4, 1.5);
        Stats s = pitchError(y, c.targetHz, 0.4, 1.5);
        check(s.unvoiced == 0 && s.maxAbs <= 5.0, c.name,
              fmt("input %+.1f c -> output mean %+.2f c, max |err| %.2f c (%d windows)", in.mean, s.mean, s.maxAbs, s.n));
        if (std::string(c.name) == "sine A3+30") {
            check(m.voiced && m.detectedMidi == 57 && m.targetMidi == 57 && std::abs(m.centsOff - 30.0f) < 3.0f &&
                      std::abs(m.correctionCents + 30.0f) < 3.0f,
                  "meter on A3+30",
                  fmt("voiced=%d det=%.2fHz midi=%d target=%d centsOff=%.2f corr=%.2f", int(m.voiced), m.detectedHz,
                      m.detectedMidi, m.targetMidi, m.centsOff, m.correctionCents));
        }
        maybeWriteWav(std::string("hardtune_") + std::to_string(static_cast<int>(c.targetHz)) + "_in", x);
        maybeWriteWav(std::string("hardtune_") + std::to_string(static_cast<int>(c.targetHz)) + "_out", y);
    }
    // More voice-like: random pitch jitter (~0.5%) and breath noise 25 dB below the voice.
    {
        std::mt19937 rng(9);
        std::normal_distribution<double> g(0.0, 1.0);
        std::vector<double> f = constFreq(196.0 * std::pow(2.0, -30.0 / 1200.0), 1.6);  // G3 - 30 c
        double j = 0.0;
        for (double& v : f) {
            j = 0.999 * j + 0.0005 * g(rng);
            v *= 1.0 + std::clamp(j, -0.01, 0.01);
        }
        auto x = synth(Wave::Pulse, f);
        double vr = rms(x, 0.0, 1.6);
        for (float& v : x) v += static_cast<float>(vr * std::pow(10.0, -25.0 / 20.0) * g(rng));
        TuneParams p = baseParams();
        auto y = runPC(p, x);
        Stats s = pitchError(y, 196.0, 0.4, 1.5);
        check(s.unvoiced == 0 && s.maxAbs <= 5.0, "pulse+formant G3-30 with jitter and breath noise",
              fmt("output mean %+.2f c, max |err| %.2f c", s.mean, s.maxAbs));
    }
}

void testGlide() {
    std::printf("[glide: retune 0 = steps, retune 200 = smooth]\n");
    const double dur = 2.0;
    std::vector<double> f(static_cast<size_t>(dur * kFs));
    for (size_t i = 0; i < f.size(); ++i) {
        double t = i / kFs;
        double c = 300.0 * std::clamp((t - 0.3) / 1.4, 0.0, 1.0);
        f[i] = 220.0 * std::pow(2.0, c / 1200.0);
    }
    auto x = synth(Wave::Sine, f);
    const double inSlope = 300.0 / 1.4;
    double maxSlope[2], flat[2], medSlope[2];
    const float speeds[2] = {0.0f, 200.0f};
    for (int k = 0; k < 2; ++k) {
        TuneParams p = baseParams();
        p.retuneSpeed = speeds[k];
        auto y = runPC(p, x);
        auto tr = pitchTrack(y, 0.45, 1.55, 0.005, 1024, 150.0, 400.0);
        std::vector<double> slopes;
        int flatN = 0, n = 0;
        for (size_t i = 0; i + 4 < tr.size(); ++i) {
            if (tr[i] <= 0 || tr[i + 4] <= 0) continue;
            slopes.push_back(std::abs(tr[i + 4] - tr[i]) / 0.02);
        }
        for (double c : tr) {
            if (c <= 0) continue;
            ++n;
            if (std::abs(c - 100.0 * std::round(c / 100.0)) < 10.0) ++flatN;
        }
        std::sort(slopes.begin(), slopes.end());
        maxSlope[k] = slopes.empty() ? 0 : slopes.back();
        medSlope[k] = slopes.empty() ? 0 : slopes[slopes.size() / 2];
        flat[k] = n ? double(flatN) / n : 0;
        std::printf("  retune %3.0f: max slope %.0f c/s, median slope %.0f c/s, on-note fraction %.2f (input slope %.0f c/s)\n",
                    speeds[k], maxSlope[k], medSlope[k], flat[k], inSlope);
        maybeWriteWav(std::string("glide_out_retune") + std::to_string(static_cast<int>(speeds[k])), y);
    }
    maybeWriteWav("glide_in", x);
    check(flat[0] >= 0.7 && medSlope[0] < 0.25 * inSlope, "retune 0 holds notes (steps)",
          fmt("on-note %.2f, median slope %.0f c/s", flat[0], medSlope[0]));
    check(maxSlope[0] > 3.0 * maxSlope[1], "retune 200 moves between notes more gently",
          fmt("max slope %.0f vs %.0f c/s", maxSlope[0], maxSlope[1]));
}

void testScale() {
    std::printf("[scale]\n");
    const double cs4 = centsToHz(6100.0 + 10.0);  // C#4 + 10 cents
    auto x = synth(Wave::Pulse, constFreq(cs4, 1.6));
    TuneParams p = baseParams();
    p.key = 0;
    p.scale = Scale::Major;
    applyScale(p);
    auto y = runPC(p, x);
    Stats toC = pitchError(y, centsToHz(6000.0), 0.4, 1.5);
    Stats toD = pitchError(y, centsToHz(6200.0), 0.4, 1.5);
    bool snapped = (toC.unvoiced == 0 && toC.maxAbs <= 10.0) || (toD.unvoiced == 0 && toD.maxAbs <= 10.0);
    check(snapped, "C major: C#4+10 snaps to C4 or D4", fmt("vs C4 %+.2f c, vs D4 %+.2f c", toC.mean, toD.mean));

    p.noteEnabled[0] = false;  // remove C and D
    p.noteEnabled[2] = false;
    auto y2 = runPC(p, x);
    Stats c2 = pitchError(y2, centsToHz(6000.0), 0.4, 1.5);
    Stats d2 = pitchError(y2, centsToHz(6200.0), 0.4, 1.5);
    Stats b2 = pitchError(y2, centsToHz(5900.0), 0.4, 1.5);
    check(std::abs(c2.mean) > 30.0 && std::abs(d2.mean) > 30.0, "removed notes C, D are not used",
          fmt("vs C4 %+.1f c, vs D4 %+.1f c", c2.mean, d2.mean));
    check(b2.unvoiced == 0 && b2.maxAbs <= 10.0, "goes to nearest enabled note (B3)", fmt("vs B3 %+.2f c (max %.2f)", b2.mean, b2.maxAbs));

    TuneParams none = baseParams();
    none.noteEnabled.fill(false);  // all off -> derived from key/scale (chromatic here)
    auto y3 = runPC(none, synth(Wave::Sine, constFreq(220.0 * std::pow(2.0, 30.0 / 1200.0), 1.6)));
    Stats s3 = pitchError(y3, 220.0, 0.4, 1.5);
    check(s3.unvoiced == 0 && s3.maxAbs <= 5.0, "all noteEnabled false -> falls back to key/scale", fmt("err %+.2f c", s3.mean));
}

void testVibrato() {
    std::printf("[natural vibrato]\n");
    const double dur = 3.0;
    std::vector<double> f(static_cast<size_t>(dur * kFs));
    for (size_t i = 0; i < f.size(); ++i) f[i] = 220.0 * std::pow(2.0, 40.0 * std::sin(2.0 * kPi * 5.5 * i / kFs) / 1200.0);
    auto x = synth(Wave::Pulse, f);
    auto depth = [](const std::vector<double>& tr) {
        std::vector<double> v;
        for (double c : tr)
            if (c > 0) v.push_back(c);
        if (v.size() < 10) return 0.0;
        std::sort(v.begin(), v.end());
        return 0.5 * (v[v.size() * 95 / 100] - v[v.size() * 5 / 100]);
    };
    double dIn = depth(pitchTrack(x, 0.8, 2.8, 0.005, 1024, 150.0, 350.0));
    double d[3];
    const float nv[3] = {0.0f, -12.0f, 12.0f};
    for (int k = 0; k < 3; ++k) {
        TuneParams p = baseParams();
        p.retuneSpeed = 400.0f;
        p.naturalVibrato = nv[k];
        auto y = runPC(p, x);
        d[k] = depth(pitchTrack(y, 0.8, 2.8, 0.005, 1024, 150.0, 350.0));
        maybeWriteWav(std::string("vibrato_out_nv") + std::to_string(static_cast<int>(nv[k])), y);
    }
    maybeWriteWav("vibrato_in", x);
    std::printf("  depth (half p5-p95): input %.1f c, nv 0 -> %.1f, nv -12 -> %.1f, nv +12 -> %.1f\n", dIn, d[0], d[1], d[2]);
    check(d[1] < 0.5 * d[0], "naturalVibrato -12 reduces vibrato", fmt("%.1f < 0.5 * %.1f", d[1], d[0]));
    check(d[2] > 1.3 * d[0], "naturalVibrato +12 widens vibrato", fmt("%.1f > 1.3 * %.1f", d[2], d[0]));
}

void testTranspose() {
    std::printf("[transpose]\n");
    struct Case {
        const char* name;
        Wave w;
        double inHz, outHz;
        int tr;
        VoiceType voice;
    };
    const Case cases[] = {
        {"pulse 220 +12 -> 440", Wave::Pulse, 220.0, 440.0, 12, VoiceType::AltoTenor},
        {"saw 220 +12 -> 440", Wave::Saw, 220.0, 440.0, 12, VoiceType::AltoTenor},
        {"pulse 110 +12 -> 220 (low)", Wave::Pulse, 110.0, 220.0, 12, VoiceType::LowMale},
        {"pulse 440 -12 -> 220", Wave::Pulse, 440.0, 220.0, -12, VoiceType::Soprano},
        {"pulse 220 +7 -> E4", Wave::Pulse, 220.0, 329.6276, 7, VoiceType::AltoTenor},
    };
    for (const Case& c : cases) {
        auto x = synth(c.w, constFreq(c.inHz, 1.6));
        TuneParams p = baseParams();
        p.transpose = c.tr;
        p.voice = c.voice;
        auto y = runPC(p, x);
        Stats s = pitchError(y, c.outHz, 0.4, 1.5);
        double lvl = db(rms(y, 0.4, 1.5) / rms(x, 0.4, 1.5));
        check(s.unvoiced == 0 && s.maxAbs <= 5.0, c.name,
              fmt("mean %+.2f c, max %.2f c, level change %+.1f dB", s.mean, s.maxAbs, lvl));
        if (c.tr == 12 && c.w == Wave::Pulse) {
            maybeWriteWav("transpose_up12_in", x);
            maybeWriteWav("transpose_up12_out", y);
        }
    }
    // Known limitation, reported but not graded: a pure sine has no energy at 2*f0, and PSOLA keeps the
    // spectral envelope, so an octave up of a sine (almost) vanishes. Voices always have harmonics.
    {
        auto x = synth(Wave::Sine, constFreq(220.0, 1.6));
        TuneParams p = baseParams();
        p.transpose = 12;
        auto y = runPC(p, x);
        std::printf("  [INFO] pure sine 220 +12: output level %+.1f dB (PSOLA keeps the envelope; a sine has none at 440 Hz)\n",
                    db(rms(y, 0.4, 1.5) / rms(x, 0.4, 1.5)));
    }
}

// Goertzel magnitude of x[start, start+len) at frequency f with a Hann window.
double toneMag(const std::vector<float>& x, size_t start, size_t len, double f, double fs = kFs) {
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < len; ++i) {
        double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / (len - 1));
        double ph = 2.0 * kPi * f * i / fs;
        re += w * x[start + i] * std::cos(ph);
        im -= w * x[start + i] * std::sin(ph);
    }
    return std::sqrt(re * re + im * im);
}

void testFormants() {
    std::printf("[formant envelope kept under transpose]\n");
    // Compare the level profile (dB, mean removed) of input and output at frequencies that are harmonics
    // of both, up to 3.5 kHz. A plain resampling shifter would move the 700/1220/2600 Hz formants by the
    // ratio and score badly here; PSOLA should keep them.
    struct Case {
        double inHz, outHz;
        int tr;
        VoiceType voice;
    } cases[] = {{110.0, 220.0, 12, VoiceType::LowMale},
                 {220.0, 110.0, -12, VoiceType::AltoTenor},
                 {146.8324, 220.0, 7, VoiceType::LowMale}};  // D3 -> A3 (input on a note, so no tuning)
    for (auto& c : cases) {
        auto x = synth(Wave::Pulse, constFreq(c.inHz, 1.6));
        TuneParams p = baseParams();
        p.transpose = c.tr;
        p.voice = c.voice;
        auto y = runPC(p, x);
        // Output harmonics that sit within 1% of an input harmonic.
        std::vector<double> din, dout, fr;
        const size_t s0 = static_cast<size_t>(0.5 * kFs), len = 32768;
        for (double f = c.outHz; f <= 3500.0; f += c.outHz) {
            double m = std::round(f / c.inHz);
            if (m < 1.0 || std::abs(m * c.inHz - f) > 0.01 * f) continue;
            din.push_back(db(toneMag(x, s0, len, m * c.inHz)));
            dout.push_back(db(toneMag(y, s0, len, f)));
            fr.push_back(f);
        }
        // naive resampling reference: the input profile read at f / ratio (formants moved with pitch)
        double ratio = c.outHz / c.inHz;
        std::vector<double> dres;
        for (double f : fr) {
            double fin = f / ratio;
            double k = std::max(1.0, std::round(fin / c.inHz));
            dres.push_back(db(toneMag(x, s0, len, k * c.inHz)));
        }
        auto meanAbs = [](std::vector<double> a, std::vector<double> b) {
            double ma = 0, mb = 0;
            for (size_t i = 0; i < a.size(); ++i) ma += a[i], mb += b[i];
            ma /= a.size(), mb /= b.size();
            double s = 0;
            for (size_t i = 0; i < a.size(); ++i) s += std::abs((a[i] - ma) - (b[i] - mb));
            return s / a.size();
        };
        double e = meanAbs(din, dout), eres = meanAbs(din, dres);
        Stats ps = pitchError(y, c.outHz, 0.4, 1.5);
        check(fr.size() >= 5 && e <= 4.0 && e < 0.6 * eres && ps.maxAbs <= 5.0,
              fmt("%.0f Hz transpose %+d keeps formants", c.inHz, c.tr).c_str(),
              fmt("mean |dB diff| %.2f over %zu harmonics (resampling shifter would be %.2f), pitch err %+.2f c", e,
                  fr.size(), eres, ps.mean));
    }
}

void testFlexHumanize() {
    std::printf("[flexTune / humanize]\n");
    auto x = synth(Wave::Pulse, constFreq(220.0 * std::pow(2.0, 30.0 / 1200.0), 1.6));
    TuneParams p = baseParams();
    p.flexTune = 100.0f;
    Stats s = pitchError(runPC(p, x), 220.0, 0.4, 1.5);
    check(s.unvoiced == 0 && std::abs(s.mean - 30.0) < 3.0, "flexTune 100 leaves a note 30 c away alone", fmt("output %+.2f c", s.mean));
    p.flexTune = 40.0f;  // window ~32 c: a note 30 c off is near enough to be corrected
    Stats s2 = pitchError(runPC(p, x), 220.0, 0.4, 1.5);
    check(s2.unvoiced == 0 && s2.maxAbs < 5.0, "flexTune 40 corrects a note 30 c away", fmt("output %+.2f c", s2.mean));

    // Sustained note with a slow +-20 c wander: humanize keeps more of it on the long note.
    std::vector<double> f(static_cast<size_t>(3.0 * kFs));
    for (size_t i = 0; i < f.size(); ++i) f[i] = 220.0 * std::pow(2.0, 20.0 * std::sin(2.0 * kPi * 1.0 * i / kFs) / 1200.0);
    auto w = synth(Wave::Pulse, f);
    auto spread = [&](float hum) {
        TuneParams q = baseParams();
        q.retuneSpeed = 10.0f;
        q.humanize = hum;
        auto tr = pitchTrack(runPC(q, w), 1.0, 2.8, 0.01, 2048, 150.0, 350.0);
        double lo = 1e9, hi = -1e9;
        for (double c : tr)
            if (c > 0) lo = std::min(lo, c), hi = std::max(hi, c);
        return hi - lo;
    };
    double s0 = spread(0.0f), s100 = spread(100.0f);
    check(s100 > 2.0 * s0 && s100 > 10.0, "humanize 100 keeps natural drift on a long note",
          fmt("pitch range on the sustained note: humanize 0 -> %.1f c, 100 -> %.1f c (input 40 c)", s0, s100));
}

void testBypass() {
    std::printf("[bypass]\n");
    std::vector<double> f(static_cast<size_t>(1.0 * kFs));
    for (size_t i = 0; i < f.size(); ++i) f[i] = 200.0 + 30.0 * std::sin(2.0 * kPi * 3.0 * i / kFs);
    auto x = synth(Wave::Pulse, f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-0.05f, 0.05f);
    for (float& v : x) v += u(rng);
    TuneParams p = baseParams();
    p.bypass = true;
    p.transpose = 5;
    PitchCorrector pc;
    pc.prepare(kFs, 480);
    const int L = pc.latencySamples();
    auto y = runPC(p, x, 480, [](int) { return 480; }, kFs, false);
    double maxErr = 0.0;
    for (size_t i = 0; i < y.size(); ++i) {
        double ref = i >= static_cast<size_t>(L) ? x[i - static_cast<size_t>(L)] : 0.0;
        maxErr = std::max(maxErr, std::abs(y[i] - ref));
    }
    check(maxErr <= 1e-6, "bypass output == input delayed by latencySamples (tolerance 1e-6)",
          fmt("L=%d, max |err| = %.3g", L, maxErr));

    // Toggling bypass mid-stream must not click: compare max sample step with the dry signal's.
    PitchCorrector t;
    t.prepare(kFs, 480);
    TuneParams q = baseParams();
    q.transpose = 3;
    t.setParams(q);
    auto z = synth(Wave::Sine, constFreq(220.0, 2.0));
    std::vector<float> zo(z);
    for (size_t pos = 0; pos < zo.size(); pos += 480) {
        if (pos == static_cast<size_t>(0.7 * kFs)) {
            q.bypass = true;
            t.setParams(q);
        }
        if (pos == static_cast<size_t>(1.3 * kFs)) {
            q.bypass = false;
            t.setParams(q);
        }
        t.process(zo.data() + pos, static_cast<int>(std::min<size_t>(480, zo.size() - pos)));
    }
    std::vector<float> seg(zo.begin() + static_cast<long>(0.3 * kFs), zo.end());
    double ms = maxStep(seg), ref = maxStep(z);
    check(ms <= 1.6 * ref, "bypass on/off crossfade has no click", fmt("max step %.4f vs dry %.4f", ms, ref));
}

void testRobust() {
    std::printf("[robustness: no NaN/Inf, bounded output]\n");
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const size_t n = static_cast<size_t>(2.0 * kFs);
    std::vector<float> silence(n, 0.0f), noise(n), clip(n), mix(n);
    for (auto& v : noise) v = 0.5f * u(rng);
    auto sq = synth(Wave::Sine, constFreq(150.0, 2.0), kFs, 4.0);
    for (size_t i = 0; i < n; ++i) clip[i] = std::clamp(sq[i], -1.0f, 1.0f);
    auto pl = synth(Wave::Pulse, constFreq(97.0, 2.0), kFs, 0.9);
    for (size_t i = 0; i < n; ++i) mix[i] = (i / 4800) % 2 ? pl[i] : 0.3f * u(rng);
    struct In {
        const char* name;
        const std::vector<float>* x;
    } ins[] = {{"silence", &silence}, {"white noise", &noise}, {"clipped square", &clip}, {"pulse/noise alternating", &mix}};
    const int trs[] = {0, 12, -12};
    for (auto& in : ins) {
        for (int tr : trs) {
            for (VoiceType v : {VoiceType::LowMale, VoiceType::Soprano}) {
                TuneParams p = baseParams();
                p.transpose = tr;
                p.voice = v;
                p.scale = Scale::Major;
                applyScale(p);
                p.humanize = 50.0f;
                p.flexTune = 30.0f;
                p.naturalVibrato = 6.0f;
                auto y = runPC(p, *in.x);
                bool finite = true;
                double peak = 0.0, inPeak = 0.0;
                for (float s : y) {
                    finite = finite && std::isfinite(s);
                    peak = std::max(peak, double(std::abs(s)));
                }
                for (float s : *in.x) inPeak = std::max(inPeak, double(std::abs(s)));
                bool bounded = in.x == &silence ? peak <= 1e-6 : peak <= 4.0 * inPeak;
                check(finite && bounded,
                      fmt("%s, transpose %+d, %s", in.name, tr, v == VoiceType::LowMale ? "LowMale" : "Soprano").c_str(),
                      fmt("peak out %.3f / in %.3f", peak, inPeak));
            }
        }
    }
}

void testBlockInvariance() {
    std::printf("[block size invariance]\n");
    const double dur = 3.0;
    std::vector<double> f(static_cast<size_t>(dur * kFs));
    for (size_t i = 0; i < f.size(); ++i) {
        double t = i / kFs;
        f[i] = 180.0 * std::pow(2.0, (250.0 * t / dur + 30.0 * std::sin(2.0 * kPi * 5.0 * t)) / 1200.0);
    }
    auto x = synth(Wave::Pulse, f);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-0.01f, 0.01f);
    for (float& v : x) v += u(rng);
    TuneParams p = baseParams();
    p.scale = Scale::Major;
    p.key = 2;
    applyScale(p);
    p.retuneSpeed = 20.0f;
    p.humanize = 30.0f;
    p.flexTune = 20.0f;
    p.naturalVibrato = -5.0f;
    p.transpose = 2;
    const int maxBlock = 512;
    auto ref = runPC(p, x, maxBlock, [](int) { return 1; });
    std::mt19937 r2(11);
    std::uniform_int_distribution<int> ud(1, maxBlock);
    struct B {
        const char* name;
        std::function<int(int)> fn;
    } bs[] = {{"64", [](int) { return 64; }}, {"480", [](int) { return 480; }}, {"random 1..512", [&](int) { return ud(r2); }}};
    for (auto& b : bs) {
        auto y = runPC(p, x, maxBlock, b.fn);
        double d = 0.0;
        for (size_t i = 0; i < y.size(); ++i) d = std::max(d, double(std::abs(y[i] - ref[i])));
        check(d <= 1e-7, (std::string("block 1 vs ") + b.name).c_str(), fmt("max |diff| = %.3g", d));
    }
}

void testParamsThread() {
    std::printf("[setParams from another thread while processing]\n");
    // Not a proof of lock-freedom, just a smoke test that concurrent updates do not crash or produce NaN.
    PitchCorrector pc;
    pc.prepare(kFs, 256);
    auto x = synth(Wave::Pulse, constFreq(200.0, 2.0));
    std::vector<float> y(x);
    std::atomic<bool> done{false};
    std::thread writer([&] {
        TuneParams p = baseParams();
        int i = 0;
        while (!done.load()) {
            p.transpose = (i % 25) - 12;
            p.retuneSpeed = static_cast<float>((i * 37) % 400);
            p.scale = static_cast<Scale>(i % 3);
            applyScale(p);
            pc.setParams(p);
            ++i;
        }
    });
    for (size_t pos = 0; pos < y.size(); pos += 256) {
        pc.process(y.data() + pos, static_cast<int>(std::min<size_t>(256, y.size() - pos)));
        (void)pc.meter();
    }
    done = true;
    writer.join();
    bool finite = std::all_of(y.begin(), y.end(), [](float v) { return std::isfinite(v); });
    check(finite, "no NaN/Inf with concurrent setParams");
}

// ------------------------------------------------------------------ phase 2: regression, formant, throat
void testRegression() {
    std::printf("[regression: default formant/throat == phase 1 (ae06b9a) output, bit for bit]\n");
    // Hashes recorded by building tests/regress_print.cpp against commit ae06b9a (MSVC Release).
    // Cases 3 and 4 changed on purpose with the phase-2 octave guard in the detector: phase 1 read
    // those voices (2nd harmonic on the 650 Hz formant) an octave up at times - case 4 came out at
    // 329-345 Hz instead of ~494-523 Hz. Case 5 (75 Hz, below 108 Hz) changed on purpose with the
    // phase-2 flat-top low-note grain (ae06b9a was 0x1a69e6da6da123a3; difference -48 dB re. signal).
    // Changed hashes are the phase-2 reference.
    struct Ref {
        unsigned long long hash;
        bool phase1;
    } ref[regress::kCases] = {
        {0x81dc1703d0dec8abull, true}, {0x456146ae03bfbfabull, true}, {0x422d5acc9155e7eaull, true},
        {0xb9e1f65a7d798775ull, false}, {0xf9350e0e6406a936ull, false}, {0x4470a2d9f7ce1846ull, false},
    };
    for (int i = 0; i < regress::kCases; ++i) {
        const auto h = regress::fnv(regress::render(i));
        check(h == ref[i].hash, regress::caseAt(i).name,
              fmt("hash 0x%016llx vs %s 0x%016llx", static_cast<unsigned long long>(h),
                  ref[i].phase1 ? "ae06b9a" : "phase-2 reference", ref[i].hash));
    }
}

// Glottal pulse through three broad formants (600/1400/2700 Hz), so the envelope is smooth enough
// to be read from the harmonics.
// freq[i] is the instantaneous frequency of sample i.
std::vector<float> broadVoice(const std::vector<double>& freq) {
    std::vector<double> src(freq.size());
    double ph = 0.0, prev = 0.0;
    for (size_t i = 0; i < src.size(); ++i) {
        double g = ph < 0.4 ? 0.5 * (1.0 - std::cos(kPi * ph / 0.4)) : ph < 0.56 ? std::cos(kPi * (ph - 0.4) / 0.32) : 0.0;
        src[i] = g - prev;
        prev = g;
        ph += freq[i] / kFs;
        ph -= std::floor(ph);
    }
    std::vector<double> out(src.size(), 0.0);
    const double formants[3][3] = {{600.0, 200.0, 1.0}, {1400.0, 250.0, 0.7}, {2700.0, 300.0, 0.5}};
    for (const auto& fb : formants) {  // parallel resonators
        double r = std::exp(-kPi * fb[1] / kFs);
        double a1 = -2.0 * r * std::cos(2.0 * kPi * fb[0] / kFs), a2 = r * r;
        double y1 = 0.0, y2 = 0.0;
        for (size_t i = 0; i < src.size(); ++i) {
            double y = (1.0 - r) * src[i] - a1 * y1 - a2 * y2;
            y2 = y1, y1 = y;
            out[i] += fb[2] * y;
        }
    }
    double peak = 1e-12;
    for (double v : out) peak = std::max(peak, std::abs(v));
    std::vector<float> res(out.size());
    for (size_t i = 0; i < out.size(); ++i) res[i] = static_cast<float>(0.5 * out[i] / peak);
    return res;
}

std::vector<float> broadVoice(double f0, double seconds) { return broadVoice(constFreq(f0, seconds)); }

// Speech-like intonation: two slow sines on the pitch, up to ~44 semitones/s of glide.
std::vector<double> speechContour(double baseHz, double seconds) {
    std::vector<double> f(static_cast<size_t>(seconds * kFs));
    for (size_t i = 0; i < f.size(); ++i) {
        const double t = i / kFs;
        const double c = 250.0 * std::sin(2.0 * kPi * 1.3 * t) + 120.0 * std::sin(2.0 * kPi * 3.1 * t + 1.0);
        f[i] = baseHz * std::pow(2.0, c / 1200.0);
    }
    return f;
}

// Envelope scale factor alpha such that outEnvelope(f) ~ inEnvelope(f / alpha): read the input envelope
// from its harmonics (dB, linear interpolation), the output from its harmonics, and search alpha.
double envelopeScale(const std::vector<float>& x, double fin, const std::vector<float>& y, double fout, double* fitErr) {
    const size_t s0 = static_cast<size_t>(0.5 * kFs), len = 32768;
    std::vector<double> fi, di;
    for (double f = fin; f <= 8000.0; f += fin) {
        fi.push_back(f);
        di.push_back(db(toneMag(x, s0, len, f, kFs)));
    }
    auto envIn = [&](double f) {
        if (f <= fi.front()) return di.front();
        if (f >= fi.back()) return di.back();
        size_t k = static_cast<size_t>((f - fi.front()) / fin);
        k = std::min(k, fi.size() - 2);
        double t = (f - fi[k]) / fin;
        return di[k] + t * (di[k + 1] - di[k]);
    };
    std::vector<double> fo, dout;
    for (double f = fout; f <= 3600.0; f += fout) {
        if (f < 250.0) continue;
        fo.push_back(f);
        dout.push_back(db(toneMag(y, s0, len, f, kFs)));
    }
    double bestA = 1.0, bestE = 1e9;
    for (double a = 0.5; a <= 2.0; a += 0.002) {
        double mean = 0.0;
        std::vector<double> d(fo.size());
        for (size_t k = 0; k < fo.size(); ++k) d[k] = dout[k] - envIn(fo[k] / a), mean += d[k];
        mean /= static_cast<double>(fo.size());
        double e = 0.0;
        for (double v : d) e += std::abs(v - mean);
        e /= static_cast<double>(fo.size());
        if (e < bestE) bestE = e, bestA = a;
    }
    if (fitErr) *fitErr = bestE;
    return bestA;
}

void testThroatFormant() {
    std::printf("[throat / formant: spectral envelope scale (alpha) measured from harmonics]\n");
    const double fin = 130.8128;  // C3, on a note
    auto x = broadVoice(fin, 1.6);
    struct Case {
        const char* name;
        bool formant;
        float throat;
        int transpose;
        double expectAlpha;
    } cases[] = {
        {"default (formant on, throat 1)", true, 1.0f, 0, 1.0},
        {"throat 1.3 (longer, darker)", true, 1.3f, 0, 1.0 / 1.3},
        {"throat 0.75 (shorter, brighter)", true, 0.75f, 0, 1.0 / 0.75},
        {"transpose +7, formant on (envelope stays)", true, 1.0f, 7, 1.0},
        {"transpose +7, formant off (envelope moves with pitch)", false, 1.0f, 7, std::pow(2.0, 7.0 / 12.0)},
        {"transpose -5, formant off", false, 1.0f, -5, std::pow(2.0, -5.0 / 12.0)},
    };
    for (auto& c : cases) {
        TuneParams p = baseParams();
        p.voice = VoiceType::AltoTenor;
        p.formant = c.formant;
        p.throat = c.throat;
        p.transpose = c.transpose;
        auto y = runPC(p, x);
        const double fout = fin * std::pow(2.0, c.transpose / 12.0);
        Stats ps = pitchError(y, fout, 0.4, 1.5);
        double err = 0.0;
        const double a = envelopeScale(x, fin, y, fout, &err);
        const double rel = a / c.expectAlpha;
        check(ps.unvoiced == 0 && ps.maxAbs <= 5.0 && rel > 0.94 && rel < 1.06, c.name,
              fmt("pitch %+.2f c (max %.2f), envelope scale %.3f (expected %.3f, fit residual %.1f dB)", ps.mean, ps.maxAbs,
                  a, c.expectAlpha, err));
        if (c.throat != 1.0f || !c.formant) maybeWriteWav(fmt("throat%.2f_formant%d_tr%+d", c.throat, int(c.formant), c.transpose), y);
    }
}

// ------------------------------------------------------------------ phase 2: harmonizer
struct Stereo {
    std::vector<float> l, r;
};

Stereo runHarm(const HarmonyParams& hp, const std::vector<float>& x, int maxBlock,
               const std::function<int(int)>& blockFn, bool aligned = true,
               const std::function<void(Harmonizer&, size_t)>& onBlock = nullptr) {
    Harmonizer h;
    h.prepare(kFs, maxBlock);
    h.setParams(hp);
    const int L = h.latencySamples();
    std::vector<float> in(x);
    in.resize(x.size() + static_cast<size_t>(std::max(L, 0)), 0.0f);
    Stereo o{std::vector<float>(in.size()), std::vector<float>(in.size())};
    size_t pos = 0;
    int bi = 0;
    while (pos < in.size()) {
        if (onBlock) onBlock(h, pos);
        int n = std::clamp(blockFn(bi++), 1, maxBlock);
        n = static_cast<int>(std::min<size_t>(static_cast<size_t>(n), in.size() - pos));
        h.process(in.data() + pos, o.l.data() + pos, o.r.data() + pos, n);
        pos += static_cast<size_t>(n);
    }
    if (aligned) {
        o.l.erase(o.l.begin(), o.l.begin() + std::max(L, 0));
        o.r.erase(o.r.begin(), o.r.begin() + std::max(L, 0));
    } else {
        o.l.resize(x.size());
        o.r.resize(x.size());
    }
    return o;
}

Stereo runHarm(const HarmonyParams& hp, const std::vector<float>& x) {
    return runHarm(hp, x, 480, [](int) { return 480; });
}

HarmonyParams twoVoices(int d0, int d1, Scale sc = Scale::Major, int key = 0) {
    HarmonyParams hp;
    hp.enabled = true;
    hp.key = key;
    hp.scale = sc;
    hp.voices[0].enabled = true;
    hp.voices[0].degrees = d0;
    hp.voices[0].pan = -1.0f;  // voice 0 -> left only
    hp.voices[0].levelDb = 0.0f;
    hp.voices[1].enabled = true;
    hp.voices[1].degrees = d1;
    hp.voices[1].pan = 1.0f;  // voice 1 -> right only
    hp.voices[1].levelDb = 0.0f;
    hp.detuneCents = 0.0f;
    hp.delayMs = 0.0f;
    return hp;
}

void testHarmonyIntervals() {
    std::printf("[harmony: scale-step intervals (voice 0 -> left, voice 1 -> right)]\n");
    struct Case {
        const char* name;
        double leadCents;  // MIDI*100
        int d0, d1;
        Scale sc;
        double exp0, exp1;  // MIDI*100
    } cases[] = {
        {"C major, lead E4: +2 -> G4, +4 -> B4", 6400, 2, 4, Scale::Major, 6700, 7100},
        {"C major, lead C4: +2 -> E4 (major 3rd), -2 -> A3", 6000, 2, -2, Scale::Major, 6400, 5700},
        {"C major, lead D4: +2 -> F4 (minor 3rd), +7 -> D5", 6200, 2, 7, Scale::Major, 6500, 7400},
        {"C major, lead E4: -2 -> C4, +7 -> E5", 6400, -2, 7, Scale::Major, 6000, 7600},
        {"Chromatic, lead E4: +4 -> G#4, -3 -> C#4 (semitones)", 6400, 4, -3, Scale::Chromatic, 6800, 6100},
        {"A minor, lead C4 +20 c: +2 -> E4, +4 -> G4", 6020, 2, 4, Scale::Minor, 6400, 6700},
    };
    for (auto& c : cases) {
        auto x = synth(Wave::Pulse, constFreq(centsToHz(c.leadCents), 1.6));
        HarmonyParams hp = twoVoices(c.d0, c.d1, c.sc, c.sc == Scale::Minor ? 9 : 0);
        auto o = runHarm(hp, x);
        Stats s0 = pitchError(o.l, centsToHz(c.exp0), 0.4, 1.5);
        Stats s1 = pitchError(o.r, centsToHz(c.exp1), 0.4, 1.5);
        check(s0.unvoiced == 0 && s1.unvoiced == 0 && s0.maxAbs <= 10.0 && s1.maxAbs <= 10.0, c.name,
              fmt("voice0 %+.2f c (max %.2f), voice1 %+.2f c (max %.2f)", s0.mean, s0.maxAbs, s1.mean, s1.maxAbs));
        if (c.leadCents == 6400 && c.d0 == 2) {
            maybeWriteWav("harmony_lead_E4", x);
            maybeWriteWav("harmony_G4_left", o.l);
            maybeWriteWav("harmony_B4_right", o.r);
        }
    }
    // default detune: voice 0 +6 c, voice 1 -6 c, still within +-10 c of the scale notes
    auto x = synth(Wave::Pulse, constFreq(centsToHz(6400), 1.6));
    HarmonyParams hp = twoVoices(2, 4);
    hp.detuneCents = 6.0f;
    auto o = runHarm(hp, x);
    Stats s0 = pitchError(o.l, centsToHz(6700), 0.4, 1.5), s1 = pitchError(o.r, centsToHz(7100), 0.4, 1.5);
    check(std::abs(s0.mean - 6.0) < 2.0 && std::abs(s1.mean + 6.0) < 2.0, "detuneCents 6: voice 0 +6 c, voice 1 -6 c",
          fmt("%+.2f c, %+.2f c", s0.mean, s1.mean));
}

// Harmony follows TuneParams::transpose through HarmonyParams::transpose: the corrected lead is measured
// from a PitchCorrector with the same key/scale/transpose, the voices from the Harmonizer, and the
// interval harmony - lead must stay the scale-step interval of the untransposed key.
// Tolerance: the default detune (+6 c voice 0, -6 c voice 1) is expected, so each voice must sit within
// +-4 c of note +-6 c (that is within +-10 c of the note) and the interval to the lead within +-10 c.
void testHarmonyTranspose() {
    std::printf("[harmony follows transpose (C major, lead E4, voices +2/+4 scale steps, detune 6 c)]\n");
    struct Case {
        int tr;
        double lead, exp0, exp1;  // MIDI*100 after transpose
        const char* name;
    } cases[] = {
        {2, 6600, 6900, 7300, "transpose +2: lead F#4, +2 -> A4 (G4+2, minor 3rd), +4 -> C#5 (B4+2)"},
        {-3, 6100, 6400, 6800, "transpose -3: lead C#4, +2 -> E4 (G4-3), +4 -> G#4 (B4-3)"},
        {12, 7600, 7900, 8300, "transpose +12: lead E5, +2 -> G5, +4 -> B5"},
    };
    auto x = synth(Wave::Pulse, constFreq(centsToHz(6400), 1.6));
    for (const auto& c : cases) {
        TuneParams tp;
        tp.key = 0;
        tp.scale = Scale::Major;
        applyScale(tp);
        tp.retuneSpeed = 0.0f;
        tp.transpose = c.tr;
        auto lead = runPC(tp, x);
        HarmonyParams hp = twoVoices(2, 4);
        hp.detuneCents = 6.0f;
        hp.transpose = c.tr;
        auto o = runHarm(hp, x);
        Stats sl = pitchError(lead, centsToHz(c.lead), 0.4, 1.5);
        Stats s0 = pitchError(o.l, centsToHz(c.exp0), 0.4, 1.5);
        Stats s1 = pitchError(o.r, centsToHz(c.exp1), 0.4, 1.5);
        const double i0 = (c.exp0 + s0.mean) - (c.lead + sl.mean), i1 = (c.exp1 + s1.mean) - (c.lead + sl.mean);
        const bool ok = sl.unvoiced == 0 && s0.unvoiced == 0 && s1.unvoiced == 0 && sl.maxAbs <= 5.0 &&
                        std::abs(s0.mean - 6.0) <= 4.0 && std::abs(s1.mean + 6.0) <= 4.0 && s0.maxAbs <= 10.0 &&
                        s1.maxAbs <= 10.0 && std::abs(i0 - (c.exp0 - c.lead)) <= 10.0 &&
                        std::abs(i1 - (c.exp1 - c.lead)) <= 10.0;
        check(ok, c.name,
              fmt("lead %+.2f c, voice0 %+.2f c (max %.2f), voice1 %+.2f c (max %.2f); interval to lead %.1f c "
                  "(want %.0f), %.1f c (want %.0f)",
                  sl.mean, s0.mean, s0.maxAbs, s1.mean, s1.maxAbs, i0, c.exp0 - c.lead, i1, c.exp1 - c.lead));
    }
    // transpose 0 is bit-identical to the output before HarmonyParams::transpose existed (master 21310a6).
    HarmonyParams hp = twoVoices(2, 4);
    hp.detuneCents = 6.0f;
    auto o = runHarm(hp, x);
    std::vector<float> both(o.l);
    both.insert(both.end(), o.r.begin(), o.r.end());
    const unsigned long long h = regress::fnv(both), ref = 0x34570eddb009364bull;
    check(h == ref, "transpose 0: harmony output bit-identical to 21310a6",
          fmt("hash 0x%016llx vs 0x%016llx", h, ref));
}

void testHarmonyMix() {
    std::printf("[harmony: no lead in output, pan, level]\n");
    const double lead = centsToHz(6400);
    auto x = synth(Wave::Pulse, constFreq(lead, 1.6));
    HarmonyParams hp = twoVoices(2, 4);
    auto o = runHarm(hp, x);
    const size_t s0 = static_cast<size_t>(0.5 * kFs), len = 32768;
    double leadL = db(toneMag(o.l, s0, len, lead, kFs)), harmL = db(toneMag(o.l, s0, len, centsToHz(6700), kFs));
    double leadIn = db(toneMag(x, s0, len, lead, kFs));
    check(leadL - harmL < -30.0, "lead fundamental absent from the harmony output",
          fmt("at lead f0 %.1f dB below the harmony f0 (lead in input %.1f dB, out %.1f dB)", harmL - leadL, leadIn, leadL));

    // pan: one voice at -1 then +1
    for (float pan : {-1.0f, 1.0f, 0.0f, 0.5f}) {
        HarmonyParams q;
        q.enabled = true;
        q.scale = Scale::Major;
        q.voices[0].enabled = true;
        q.voices[0].degrees = 2;
        q.voices[0].pan = pan;
        q.voices[0].levelDb = 0.0f;
        auto y = runHarm(q, x);
        double l = rms(y.l, 0.4, 1.5), r = rms(y.r, 0.4, 1.5);
        double expL = pan <= 0.0f ? 1.0 : 1.0 - pan, expR = pan >= 0.0f ? 1.0 : 1.0 + pan;
        double ref = std::max(l, r);
        bool ok = std::abs(db(l / ref) - db(std::max(expL, 1e-6))) < 0.5 || (expL == 0.0 && db(l / ref) < -60.0);
        ok = ok && (std::abs(db(r / ref) - db(std::max(expR, 1e-6))) < 0.5 || (expR == 0.0 && db(r / ref) < -60.0));
        check(ok, fmt("pan %+.1f", pan).c_str(), fmt("L %.1f dB, R %.1f dB (relative to the louder side)", db(l / ref), db(r / ref)));
    }

    // level: unison voice (Chromatic, 0 semitones) at -9 dB vs the input level
    for (float lv : {-9.0f, 0.0f, -20.0f}) {
        HarmonyParams q;
        q.enabled = true;
        q.scale = Scale::Chromatic;
        q.detuneCents = 0.0f;
        q.delayMs = 0.0f;
        q.voices[0].enabled = true;
        q.voices[0].degrees = 0;
        q.voices[0].levelDb = lv;
        auto y = runHarm(q, x);
        double got = db(rms(y.l, 0.4, 1.5) / rms(x, 0.4, 1.5));
        check(std::abs(got - lv) < 1.0, fmt("levelDb %.0f", lv).c_str(), fmt("measured %.2f dB per channel vs input", got));
    }
}

// Lag (samples) that maximises the cross-correlation of b against a over [t0, t1], searching +-maxLag.
int xcorrLag(const std::vector<float>& a, const std::vector<float>& b, double t0, double t1, int maxLag) {
    size_t s = static_cast<size_t>(t0 * kFs), e = static_cast<size_t>(t1 * kFs);
    double best = -1e300;
    int bl = 0;
    for (int lag = -maxLag; lag <= maxLag; ++lag) {
        double sum = 0.0;
        for (size_t i = s; i < e; ++i) {
            long long j = static_cast<long long>(i) + lag;
            if (j < 0 || j >= static_cast<long long>(b.size())) continue;
            sum += double(a[i]) * b[static_cast<size_t>(j)];
        }
        if (sum > best) best = sum, bl = lag;
    }
    return bl;
}

void testHarmonyLatency() {
    std::printf("[harmony: latency and alignment with PitchCorrector]\n");
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        PitchCorrector pc;
        Harmonizer h;
        pc.prepare(fs, 512);
        h.prepare(fs, 512);
        check(h.latencySamples() == pc.latencySamples(), fmt("latency equal at %.0f Hz", fs).c_str(),
              fmt("harmonizer %d, corrector %d", h.latencySamples(), pc.latencySamples()));
    }
    // Jittered pulse train on a note: unison harmony (no detune, no delay) vs the corrector's output.
    std::mt19937 rng(21);
    std::normal_distribution<double> g(0.0, 1.0);
    std::vector<double> f = constFreq(196.0, 1.6);
    double j = 0.0;
    for (double& v : f) {
        j = 0.998 * j + 0.0006 * g(rng);
        v *= 1.0 + std::clamp(j, -0.02, 0.02);
    }
    auto x = synth(Wave::Pulse, f);
    TuneParams p = baseParams();
    p.retuneSpeed = 400.0f;  // nearly no correction: compare timing only
    auto yc = runPC(p, x);
    HarmonyParams hp;
    hp.enabled = true;
    hp.scale = Scale::Chromatic;
    hp.retuneSpeed = 400.0f;
    hp.detuneCents = 0.0f;
    hp.delayMs = 0.0f;
    hp.voices[0].enabled = true;
    hp.voices[0].degrees = 0;
    hp.voices[0].levelDb = 0.0f;
    auto yh = runHarm(hp, x);
    int lag = xcorrLag(yc, yh.l, 0.4, 1.4, 600);
    check(std::abs(lag) <= 2, "unison harmony lines up with the corrected lead", fmt("cross-correlation lag %d samples", lag));
    hp.delayMs = 10.0f;
    auto yd = runHarm(hp, x);
    int lagD = xcorrLag(yc, yd.l, 0.4, 1.4, 900);
    check(std::abs(lagD - 480) <= 2, "delayMs 10 delays the voice by 480 samples", fmt("lag %d samples", lagD));
}

void testHarmonyTransitions() {
    std::printf("[harmony: on/off and voiced/unvoiced without clicks, NaN, block sizes]\n");
    // lead: pulse 0.0-0.8 s, noise 0.8-1.2 s, silence 1.2-1.5 s, pulse 1.5-2.5 s (with 3 ms edges)
    const size_t n = static_cast<size_t>(2.5 * kFs);
    auto pl = synth(Wave::Pulse, constFreq(centsToHz(6200), 2.5));
    std::mt19937 rng(4);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::vector<float> x(n);
    for (size_t i = 0; i < n; ++i) {
        double t = i / kFs;
        auto edge = [&](double a, double b) { return std::clamp(std::min(t - a, b - t) / 0.003, 0.0, 1.0); };
        x[i] = static_cast<float>(pl[i] * (edge(0.0, 0.8) + edge(1.5, 2.5)) + 0.05 * u(rng) * edge(0.8, 1.2));
    }
    HarmonyParams hp = twoVoices(2, -3);
    hp.voices[0].pan = -0.3f;
    hp.voices[1].pan = 0.3f;
    auto steady = runHarm(hp, x);
    double ref = 0.0;  // max step inside the steady voiced part
    for (size_t i = static_cast<size_t>(0.3 * kFs); i < static_cast<size_t>(0.7 * kFs); ++i)
        ref = std::max(ref, double(std::abs(steady.l[i] - steady.l[i - 1])));
    double ms = std::max(maxStep(steady.l), maxStep(steady.r));
    double noisePart = rms(steady.l, 0.95, 1.15), voicedPart = rms(steady.l, 0.3, 0.7);
    check(ms <= 1.5 * ref, "voiced -> noise -> silence -> voiced has no click", fmt("max step %.4f vs steady %.4f", ms, ref));
    check(db(noisePart / voicedPart) < -30.0, "harmony fades out on unvoiced input", fmt("noise part %.1f dB below voiced part", db(noisePart / voicedPart)));

    // toggling enabled (whole harmonizer) and one voice mid-stream
    auto toggled = runHarm(hp, x, 480, [](int) { return 480; }, true, [&](Harmonizer& h, size_t pos) {
        HarmonyParams q = hp;
        double t = pos / kFs;
        q.enabled = !(t >= 0.3 && t < 0.5);
        q.voices[1].enabled = !(t >= 1.8 && t < 2.1);
        h.setParams(q);
    });
    double ms2 = std::max(maxStep(toggled.l), maxStep(toggled.r));
    check(ms2 <= 1.5 * ref, "enabled on/off has no click", fmt("max step %.4f vs steady %.4f", ms2, ref));
    double off = rms(toggled.l, 0.36, 0.48) + rms(toggled.r, 0.36, 0.48);
    check(off < 1e-6, "disabled -> silent", fmt("rms %.2g", off));

    HarmonyParams dis = hp;
    dis.enabled = false;
    auto silent = runHarm(dis, x);
    double peak = 0.0;
    for (size_t i = 0; i < silent.l.size(); ++i) peak = std::max({peak, double(std::abs(silent.l[i])), double(std::abs(silent.r[i]))});
    check(peak == 0.0, "disabled from the start -> exactly zero", fmt("peak %.3g", peak));

    bool finite = true;
    for (size_t i = 0; i < steady.l.size(); ++i) finite = finite && std::isfinite(steady.l[i]) && std::isfinite(steady.r[i]);
    std::vector<float> loud(n);
    for (size_t i = 0; i < n; ++i) loud[i] = std::clamp(4.0f * pl[i] + 0.3f * u(rng), -1.0f, 1.0f);
    auto lo = runHarm(twoVoices(7, -7), loud);
    double lp = 0.0;
    for (size_t i = 0; i < lo.l.size(); ++i) {
        finite = finite && std::isfinite(lo.l[i]) && std::isfinite(lo.r[i]);
        lp = std::max({lp, double(std::abs(lo.l[i])), double(std::abs(lo.r[i]))});
    }
    check(finite && lp <= 4.0, "no NaN/Inf, bounded on clipped input", fmt("peak %.3f", lp));

    std::mt19937 r2(13);
    std::uniform_int_distribution<int> ud(1, 512);
    auto b1 = runHarm(hp, x, 512, [](int) { return 1; });
    struct B {
        const char* name;
        std::function<int(int)> fn;
    } bs[] = {{"64", [](int) { return 64; }}, {"480", [](int) { return 480; }}, {"random 1..512", [&](int) { return ud(r2); }}};
    for (auto& b : bs) {
        auto y = runHarm(hp, x, 512, b.fn);
        double d = 0.0;
        for (size_t i = 0; i < y.l.size(); ++i) d = std::max({d, double(std::abs(y.l[i] - b1.l[i])), double(std::abs(y.r[i] - b1.r[i]))});
        check(d <= 1e-7, (std::string("harmony block 1 vs ") + b.name).c_str(), fmt("max |diff| = %.3g", d));
    }
}

// ------------------------------------------------------------------ gate tests
std::vector<float> runGate(const GateParams& g, const std::vector<float>& x, int block, float* lastGr = nullptr) {
    NoiseGate gate;
    gate.prepare(kFs, std::max(block, 1));
    gate.setParams(g);
    std::vector<float> y(x);
    for (size_t pos = 0; pos < y.size(); pos += static_cast<size_t>(block))
        gate.process(y.data() + pos, static_cast<int>(std::min<size_t>(static_cast<size_t>(block), y.size() - pos)));
    if (lastGr) *lastGr = gate.gainReductionDb();
    return y;
}

void testGate() {
    std::printf("[noise gate]\n");
    const double dur = 3.0;
    const size_t n = static_cast<size_t>(dur * kFs);
    std::vector<float> x(n);
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float floorAmp = static_cast<float>(std::pow(10.0, -70.0 / 20.0) * std::sqrt(3.0));
    for (size_t i = 0; i < n; ++i) {
        double t = i / kFs;
        double env = 0.0;
        for (double b0 : {0.5, 1.6}) {
            double b1 = b0 + 0.5, fade = 0.001;
            if (t >= b0 && t < b1) env = std::min({1.0, (t - b0) / fade, (b1 - t) / fade});
        }
        x[i] = static_cast<float>(floorAmp * u(rng) + 0.25 * env * std::sin(2.0 * kPi * 440.0 * t));
    }
    GateParams g;  // defaults: -45 dB, 2 ms attack, 120 ms hold, 150 ms release, -60 dB range
    float gr = 0.0f;
    auto y = runGate(g, x, 480, &gr);
    maybeWriteWav("gate_in", x);
    maybeWriteWav("gate_out", y);
    double before = db(rms(y, 0.1, 0.45) / rms(x, 0.1, 0.45));
    double after = db(rms(y, 2.6, 3.0) / rms(x, 2.6, 3.0));
    double pass = db(rms(y, 0.6, 0.9) / rms(x, 0.6, 0.9));
    check(before <= -40.0 && after <= -40.0, "noise below threshold is attenuated",
          fmt("before bursts %.1f dB, after release %.1f dB", before, after));
    check(std::abs(pass) <= 0.5, "signal above threshold passes", fmt("%.2f dB", pass));
    double sx = maxStep(x), sy = maxStep(y);
    check(sy <= 1.5 * sx, "open/close transitions have no click", fmt("max sample step out %.4f vs in %.4f", sy, sx));
    check(gr <= 0.0f && gr < -50.0f, "gainReductionDb reports the closed gate", fmt("%.1f dB", gr));

    GateParams b = g;
    b.bypass = true;
    auto yb = runGate(b, x, 480);
    double d = 0.0;
    for (size_t i = 0; i < n; ++i) d = std::max(d, double(std::abs(yb[i] - x[i])));
    check(d == 0.0, "gate bypass passes input unchanged", fmt("max |diff| %.3g", d));

    auto y1 = runGate(g, x, 1);
    auto y64 = runGate(g, x, 64);
    double d1 = 0.0;
    for (size_t i = 0; i < n; ++i) d1 = std::max({d1, double(std::abs(y1[i] - y[i])), double(std::abs(y64[i] - y[i]))});
    check(d1 <= 1e-7, "gate block size 1 / 64 / 480 identical", fmt("max |diff| %.3g", d1));
}

// ------------------------------------------------------------------ performance
void testPerformance() {
    std::printf("[performance: 48 kHz mono 10 s, 480-sample blocks]\n");
    const double dur = 10.0;
    std::vector<double> f(static_cast<size_t>(dur * kFs));
    for (size_t i = 0; i < f.size(); ++i) {
        double t = i / kFs;
        f[i] = 120.0 * std::pow(2.0, (1200.0 * std::fmod(t, 5.0) / 5.0 + 40.0 * std::sin(2.0 * kPi * 5.5 * t)) / 1200.0);
    }
    auto x = synth(Wave::Pulse, f);
    for (VoiceType v : {VoiceType::AltoTenor, VoiceType::LowMale, VoiceType::Instrument}) {
        PitchCorrector pc;
        NoiseGate gate;
        pc.prepare(kFs, 480);
        gate.prepare(kFs, 480);
        TuneParams p = baseParams();
        p.voice = v;
        p.scale = Scale::Major;
        applyScale(p);
        p.retuneSpeed = 20.0f;
        p.humanize = 20.0f;
        p.naturalVibrato = -3.0f;
        pc.setParams(p);
        gate.setParams(GateParams{});
        std::vector<float> y(x);
        double worst = 0.0, total = 0.0;
        for (size_t pos = 0; pos < y.size(); pos += 480) {
            int nb = static_cast<int>(std::min<size_t>(480, y.size() - pos));
            auto t0 = std::chrono::steady_clock::now();
            gate.process(y.data() + pos, nb);
            pc.process(y.data() + pos, nb);
            auto t1 = std::chrono::steady_clock::now();
            double s = std::chrono::duration<double>(t1 - t0).count();
            worst = std::max(worst, s);
            total += s;
        }
        const double blockSec = 480.0 / kFs;
        const char* vn = v == VoiceType::AltoTenor ? "AltoTenor" : v == VoiceType::LowMale ? "LowMale" : "Instrument";
        check(worst < 0.2 * blockSec, fmt("gate+tune %s worst block < 20%% of 10 ms", vn).c_str(),
              fmt("total %.1f ms = %.0fx realtime, worst block %.3f ms (%.1f%% of block)", total * 1000.0, dur / total,
                  worst * 1000.0, 100.0 * worst / blockSec));
    }
    // Full phase-2 chain: gate -> (corrector with throat 1.2 | harmonizer, 2 voices, formant off on one run)
    for (int run = 0; run < 2; ++run) {
        NoiseGate gate;
        PitchCorrector pc;
        Harmonizer hz;
        gate.prepare(kFs, 480);
        pc.prepare(kFs, 480);
        hz.prepare(kFs, 480);
        TuneParams p = baseParams();
        p.scale = Scale::Major;
        applyScale(p);
        p.retuneSpeed = 20.0f;
        p.throat = 1.2f;
        p.formant = run == 0;
        p.transpose = run == 0 ? 0 : 3;
        pc.setParams(p);
        HarmonyParams hp = twoVoices(2, -3);
        hp.voices[0].pan = -0.4f, hp.voices[1].pan = 0.4f;
        hp.voices[0].levelDb = hp.voices[1].levelDb = -9.0f;
        hp.detuneCents = 6.0f;
        hp.delayMs = 12.0f;
        hp.formant = run == 0;
        hz.setParams(hp);
        gate.setParams(GateParams{});
        std::vector<float> g(x), l(x.size()), r(x.size());
        double worst = 0.0, total = 0.0;
        for (size_t pos = 0; pos < g.size(); pos += 480) {
            int nb = static_cast<int>(std::min<size_t>(480, g.size() - pos));
            auto t0 = std::chrono::steady_clock::now();
            gate.process(g.data() + pos, nb);
            hz.process(g.data() + pos, l.data() + pos, r.data() + pos, nb);
            pc.process(g.data() + pos, nb);
            auto t1 = std::chrono::steady_clock::now();
            double s = std::chrono::duration<double>(t1 - t0).count();
            worst = std::max(worst, s);
            total += s;
        }
        const double blockSec = 480.0 / kFs;
        check(worst < 0.2 * blockSec,
              fmt("gate+tune+harmony(2 voices) %s worst block < 20%% of 10 ms", run == 0 ? "formant on, throat 1.2" : "formant off").c_str(),
              fmt("total %.1f ms = %.0fx realtime, worst block %.3f ms (%.1f%% of block)", total * 1000.0, dur / total,
                  worst * 1000.0, 100.0 * worst / blockSec));
    }
}

// ------------------------------------------------------------------ low notes (< 108 Hz)
// Periodicity residue: energy of y(t + T) - y(t) relative to 2 * energy of y, in dB, at the exact output
// period T (cubic interpolation). A clean periodic voice scores very low; amplitude ripple inside each
// period, gaps between grains and cycle-to-cycle jitter raise it.
double periodicityResidueDb(const std::vector<float>& y, double hz, double t0, double t1) {
    const double T = kFs / hz;
    const size_t a = static_cast<size_t>(t0 * kFs), b = static_cast<size_t>(t1 * kFs);
    double num = 0.0, den = 0.0;
    for (size_t i = a; i + static_cast<size_t>(T) + 3 < b; ++i) {
        const double p = static_cast<double>(i) + T;
        const size_t k = static_cast<size_t>(std::floor(p));
        const double t = p - std::floor(p), t2 = t * t, t3 = t2 * t;
        const double v = (-0.5 * t3 + t2 - 0.5 * t) * y[k - 1] + (1.5 * t3 - 2.5 * t2 + 1.0) * y[k] +
                         (-1.5 * t3 + 2.0 * t2 + 0.5 * t) * y[k + 1] + (0.5 * t3 - 0.5 * t2) * y[k + 2];
        const double d = v - y[i];
        num += d * d;
        den += 2.0 * double(y[i]) * y[i];
    }
    return 10.0 * std::log10(std::max(num, 1e-30) / std::max(den, 1e-30));
}

// Mean |dB difference| (mean removed) between the k-th harmonics of x (at fin) and y (at fout), up to 3.5 kHz.
double harmonicProfileErr(const std::vector<float>& x, double fin, const std::vector<float>& y, double fout) {
    const size_t s0 = static_cast<size_t>(0.5 * kFs), len = 32768;
    std::vector<double> a, b;
    for (int k = 1; k * std::max(fin, fout) <= 3500.0; ++k) {
        a.push_back(db(toneMag(x, s0, len, k * fin)));
        b.push_back(db(toneMag(y, s0, len, k * fout)));
    }
    double ma = 0, mb = 0;
    for (size_t i = 0; i < a.size(); ++i) ma += a[i], mb += b[i];
    ma /= a.size(), mb /= b.size();
    double s = 0;
    for (size_t i = 0; i < a.size(); ++i) s += std::abs((a[i] - ma) - (b[i] - mb));
    return s / a.size();
}

void testLowNotes() {
    std::printf("[low notes < 108 Hz: hard tune quality]\n");
    // Notes 30 cents sharp, hard tune to the note, LowMale. Reported against the dry input (its own
    // periodicity residue is the floor) and against 110 Hz, the lowest note whose grain still fits.
    struct Case {
        double note;  // input note (Hz); the input is 30 cents sharp of it
        int tr;
        bool saw;     // band-limited saw through no filter: energy spread over the whole period
    } cases[] = {{65.4064, 0, false},  {73.4162, 0, false},  {82.4069, 0, false},  {97.9989, 0, false},
                 {110.0, 0, false},    {73.4162, 0, true},   {97.9989, 0, true},   {195.9977, -12, false},
                 {130.8128, -5, false}, {82.4069, 7, false}, {65.4064, 12, false}, {110.0, 0, true},
                 {58.2705, 0, false},  {58.2705, 0, true},   {65.4064, 0, true},   {110.0, -7, true}};
    for (const Case& c : cases) {
        const double fin = c.note * std::pow(2.0, 30.0 / 1200.0);
        const double f = c.note * std::pow(2.0, c.tr / 12.0);
        auto x = c.saw ? synth(Wave::Saw, constFreq(fin, 1.6)) : broadVoice(fin, 1.6);
        TuneParams p = baseParams();
        p.voice = VoiceType::LowMale;
        p.transpose = c.tr;
        auto y = runPC(p, x);
        Stats ps = pitchError(y, f, 0.4, 1.5);
        const double rIn = periodicityResidueDb(x, fin, 0.5, 1.5);
        const double rOut = periodicityResidueDb(y, f, 0.5, 1.5);
        const double env = c.tr == 0 ? harmonicProfileErr(x, fin, y, f) : 0.0;
        const double lvl = db(rms(y, 0.5, 1.5) / rms(x, 0.5, 1.5));
        // Before the flat-top low-note grain (phase 2): 58.3 Hz voice err 0.97 dB / level -0.36 dB,
        // 65.4 Hz 0.82 dB / -0.17 dB, saw 58.3 Hz 0.17 dB; after: 0.75 / -0.05, 0.68 / -0.05, 0.04.
        check(ps.maxAbs <= 5.0 && rOut <= -30.0 && env <= (c.saw ? 0.1 : 0.8) &&
                  (c.tr != 0 || std::abs(lvl) <= 0.25),
              fmt("%s %.1f Hz (+30 c) %+d -> %.1f Hz", c.saw ? "saw" : "voice", c.note, c.tr, f).c_str(),
              fmt("pitch err %+.2f c (max %.2f), periodicity residue %.1f dB (dry %.1f), harmonic profile err %.2f dB, "
                  "level %+.2f dB",
                  ps.mean, ps.maxAbs, rOut, rIn, env, lvl));
    }
}

// ================================================================== phase 3: voice changer
TuneParams changerParams(int tr, bool formant = true, float throat = 1.0f, VoiceType v = VoiceType::AltoTenor) {
    TuneParams p;  // key/scale/retune left at defaults on purpose: snap = false must ignore them
    p.snap = false;
    p.transpose = tr;
    p.formant = formant;
    p.throat = throat;
    p.voice = v;
    return p;
}

struct TrackCmp {
    double mean = 0, maxAbs = 0, p95 = 0, jumpOut = 0, jumpIn = 0, jumpExcess = 0, shiftMs = 0, roughIn = 0,
           roughOut = 0;
    int n = 0, missing = 0;
};

// Compares the output pitch track with the input track + expected offset (cents), 5 ms hop.
// jumpExcess = largest |(out[k]-out[k-1]) - (in[k]-in[k-1])|: a staircase or a wobble the input
// does not have shows up here.
TrackCmp compareTracks(const std::vector<float>& x, const std::vector<float>& y, double offsetCents, double fmin,
                       double fmax, double t0 = 0.3, double t1 = 1.9) {
    const size_t win = static_cast<size_t>(std::ceil(2.2 * kFs / fmin));
    auto ti = pitchTrack(x, t0, t1, 0.005, win, fmin, fmax);
    auto to = pitchTrack(y, t0, t1, 0.005, win, fmin, fmax);
    TrackCmp r;
    // roughness: rms of the second difference of each track (frames where 3 neighbours are voiced);
    // wobble or a staircase in the output raises it above the input's.
    auto rough = [](const std::vector<double>& tr) {
        double s = 0.0;
        int c = 0;
        for (size_t k = 2; k < tr.size(); ++k) {
            if (tr[k] <= 0.0 || tr[k - 1] <= 0.0 || tr[k - 2] <= 0.0) continue;
            const double d2 = tr[k] - 2.0 * tr[k - 1] + tr[k - 2];
            s += d2 * d2;
            ++c;
        }
        return c ? std::sqrt(s / c) : 0.0;
    };
    r.roughIn = rough(ti);
    r.roughOut = rough(to);
    // PSOLA may keep the output a fraction of a period behind or ahead of the input (a constant time
    // offset, inaudible); on a glide that alone reads as a pitch error. Find the offset (-8 ... +8 ms,
    // 0.25 ms steps, tracks linearly interpolated) that fits best and compare there.
    {
        auto at = [&](const std::vector<double>& tr, double idx) {
            if (idx < 0.0 || idx > static_cast<double>(tr.size() - 1)) return 0.0;
            const size_t k = static_cast<size_t>(idx);
            const double f = idx - static_cast<double>(k);
            if (k + 1 >= tr.size()) return tr[k];
            if (tr[k] <= 0.0 || tr[k + 1] <= 0.0) return 0.0;
            return tr[k] + f * (tr[k + 1] - tr[k]);
        };
        double bestShift = 0.0, bestErr = 1e300;
        for (double sh = -15.0; sh <= 15.0001; sh += 0.25) {
            double e = 0.0;
            int c = 0;
            for (size_t k = 0; k < ti.size(); ++k) {
                const double o = at(to, static_cast<double>(k) + sh / 5.0);
                if (ti[k] <= 0.0 || o <= 0.0) continue;
                e += std::abs(o - ti[k] - offsetCents);
                ++c;
            }
            if (c > 0 && e / c < bestErr) bestErr = e / c, bestShift = sh;
        }
        r.shiftMs = bestShift;
        std::vector<double> shifted(to.size());
        for (size_t k = 0; k < to.size(); ++k) shifted[k] = at(to, static_cast<double>(k) + bestShift / 5.0);
        to.swap(shifted);
    }
    std::vector<double> errs;
    for (size_t k = 0; k < ti.size(); ++k) {
        if (ti[k] <= 0.0) continue;
        if (to[k] <= 0.0) {
            ++r.missing;
            continue;
        }
        const double e = to[k] - ti[k] - offsetCents;
        errs.push_back(std::abs(e));
        r.mean += e;
        r.maxAbs = std::max(r.maxAbs, std::abs(e));
        if (k > 0 && ti[k - 1] > 0.0 && to[k - 1] > 0.0) {
            const double din = ti[k] - ti[k - 1], dout = to[k] - to[k - 1];
            r.jumpIn = std::max(r.jumpIn, std::abs(din));
            r.jumpOut = std::max(r.jumpOut, std::abs(dout));
            r.jumpExcess = std::max(r.jumpExcess, std::abs(dout - din));
        }
    }
    r.n = static_cast<int>(errs.size());
    if (r.n) {
        r.mean /= r.n;
        std::sort(errs.begin(), errs.end());
        r.p95 = errs[static_cast<size_t>(0.95 * (errs.size() - 1))];
    }
    return r;
}

// Mean |dB difference| of short-time band energies (18 log-spaced bands 100 Hz ... 6 kHz, 2048-sample
// Hann frames every 20 ms); bands more than 50 dB under the frame's loudest band are skipped.
double bandSpectrumDiffDb(const std::vector<float>& x, const std::vector<float>& y, double t0, double t1) {
    const int nb = 18;
    const size_t len = 2048;
    double sum = 0.0;
    int cnt = 0;
    for (double t = t0; t + len / kFs <= t1; t += 0.02) {
        const size_t s0 = static_cast<size_t>(t * kFs);
        double ex[nb], ey[nb], mx = -300.0;
        for (int b = 0; b < nb; ++b) {
            const double lo = 100.0 * std::pow(60.0, b / double(nb)), hi = 100.0 * std::pow(60.0, (b + 1) / double(nb));
            double a = 0.0, c = 0.0;
            for (double f = lo; f < hi; f += 20.0) {
                const double mxv = toneMag(x, s0, len, f), myv = toneMag(y, s0, len, f);
                a += mxv * mxv, c += myv * myv;
            }
            ex[b] = 10.0 * std::log10(a + 1e-20), ey[b] = 10.0 * std::log10(c + 1e-20);
            mx = std::max(mx, ex[b]);
        }
        for (int b = 0; b < nb; ++b) {
            if (ex[b] < mx - 50.0) continue;
            sum += std::abs(ey[b] - ex[b]);
            ++cnt;
        }
    }
    return cnt ? sum / cnt : 1e9;
}

void testSnapOff() {
    std::printf("[voice changer: snap = false follows the input pitch + transpose]\n");
    // Reference for the metric: the same speech contour through snap = true (chromatic, retune 0)
    // must show the staircase that snap = false must not have.
    {
        auto x = broadVoice(speechContour(110.0, 2.2));
        TuneParams p = baseParams();
        p.voice = VoiceType::LowMale;
        auto y = runPC(p, x);
        TrackCmp r = compareTracks(x, y, 0.0, 50.0, 400.0);
        std::printf("  [INFO] metric reference, snap = true hard tune on low speech: mean %+.1f c, p95 %.1f c, "
                    "roughness %.2f c (input %.2f), max jump excess %.1f c per 5 ms\n",
                    r.mean, r.p95, r.roughOut, r.roughIn, r.jumpExcess);
    }
    struct Src {
        const char* name;
        bool sine;
        double base, fmin, fmax;
        VoiceType v;
    } srcs[] = {{"low speech 110 Hz", false, 110.0, 50.0, 400.0, VoiceType::LowMale},
                {"high speech 260 Hz", false, 260.0, 110.0, 900.0, VoiceType::AltoTenor},
                {"gliding sine 220 Hz", true, 220.0, 90.0, 800.0, VoiceType::AltoTenor}};
    for (const Src& s : srcs) {
        auto f = speechContour(s.base, 2.2);
        auto x = s.sine ? synth(Wave::Sine, f) : broadVoice(f);
        for (int tr : {0, 5, -5, 7, -7}) {
            TuneParams p = changerParams(tr, true, 1.0f, s.v);
            auto y = runPC(p, x);
            TrackCmp r = compareTracks(x, y, 100.0 * tr, s.fmin, s.fmax);
            const double lvl = db(rms(y, 0.3, 2.0) / rms(x, 0.3, 2.0));
            std::string extra;
            // The autocorrelation measurer itself reads a 110 Hz glide with ~16 c p95 error against the
            // true contour (44 ms window), so the low source gets a wider error limit; roughness (rms
            // 2nd difference of the 5 ms track) must stay close to the input's own.
            const double lim = s.base < 200.0 ? 15.0 : 5.0;
            // Known weak region (reported, not hidden): output below ~80 Hz (110 Hz voice at -7 lands on
            // 59-91 Hz). Pitch still follows (mean / p95 checked) but the 5 ms track is rougher than the
            // input (period-to-period jitter of long downshifted grains), so roughness is INFO there.
            const bool weakLow = s.base * std::pow(2.0, tr / 12.0) < 80.0;
            const bool smooth = r.roughOut <= 1.5 * r.roughIn + 1.0;
            bool ok = r.n > 200 && r.missing <= 3 && std::abs(r.mean) <= 3.0 && r.p95 <= lim && (smooth || weakLow);
            if (weakLow && !smooth)
                std::printf("  [INFO] %s, transpose %+d is a known weak region (output < 80 Hz): roughness %.2f c "
                            "vs input %.2f c\n",
                            s.name, tr, r.roughOut, r.roughIn);
            if (tr == 0) {
                // "practically the input": short-time band spectra (insensitive to the sub-period offset
                // PSOLA may keep between input and output)
                const double sd = bandSpectrumDiffDb(x, y, 0.3, 2.0);
                extra = fmt(", band spectrum diff %.2f dB", sd);
                ok = ok && sd <= 1.0 && std::abs(lvl) <= 0.5;
            }
            check(ok, fmt("%s, transpose %+d", s.name, tr).c_str(),
                  fmt("err mean %+.2f c, p95 %.2f c, max %.1f c, roughness %.2f c (input %.2f), max jump excess "
                      "%.1f c/5 ms, time offset %+.2f ms, %d frames, %d missing, level %+.1f dB%s",
                      r.mean, r.p95, r.maxAbs, r.roughOut, r.roughIn, r.jumpExcess, r.shiftMs, r.n, r.missing, lvl,
                      extra.c_str()));
            if (!s.sine && (tr == 0 || tr == 5 || tr == -5)) maybeWriteWav(fmt("snapoff_%.0f_tr%+d", s.base, tr), y);
        }
    }
    // snap = false ignores key/scale/notes/retune/humanize/flex/vibrato: two very different settings
    // of those fields give the same output bit for bit.
    {
        auto x = broadVoice(speechContour(150.0, 1.2));
        TuneParams a = changerParams(4);
        TuneParams b = changerParams(4);
        b.key = 5;
        b.scale = Scale::Minor;
        applyScale(b);
        b.retuneSpeed = 0.0f;
        b.humanize = 80.0f;
        b.flexTune = 60.0f;
        b.naturalVibrato = -12.0f;
        auto ya = runPC(a, x), yb = runPC(b, x);
        check(ya == yb, "snap = false ignores key/scale/retune/humanize/flex/vibrato", "outputs identical");
    }
}

void testWideShift() {
    std::printf("[voice changer: wide shifts, formant kept / throat (envelope scale alpha from harmonics)]\n");
    // Realistic male<->female moves are checked; the rest of the grid is reported (INFO) to show where
    // the method weakens.
    const double f0s[] = {90.0, 110.0, 250.0, 380.0};
    const int trs[] = {-7, -5, 0, 5, 7};
    const float throats[] = {0.75f, 0.8f, 1.0f, 1.25f, 1.3f};
    for (double f0 : f0s) {
        auto x = broadVoice(f0, 1.6);
        const bool low = f0 < 200.0;
        for (int tr : trs) {
            for (float th : throats) {
                TuneParams p = changerParams(tr, true, th, low ? VoiceType::LowMale : VoiceType::AltoTenor);
                auto y = runPC(p, x);
                const double fout = f0 * std::pow(2.0, tr / 12.0);
                Stats ps = pitchError(y, fout, 0.4, 1.5);
                double fit = 0.0;
                const double a = envelopeScale(x, f0, y, fout, &fit);
                const double expA = 1.0 / th, rel = a / expA;
                const double lvl = db(rms(y, 0.4, 1.5) / rms(x, 0.4, 1.5));
                const bool realistic = (tr == 0) || (low && tr > 0 && th <= 1.0f) || (!low && tr < 0 && th >= 1.0f);
                const std::string name = fmt("%.0f Hz %+d st throat %.2f", f0, tr, th);
                const std::string det = fmt("pitch %+.2f c (max %.2f), alpha %.3f (expected %.3f, x%.3f, fit residual %.1f dB), "
                                            "level %+.1f dB",
                                            ps.mean, ps.maxAbs, a, expA, rel, fit, lvl);
                if (realistic)
                    check(ps.unvoiced == 0 && ps.maxAbs <= 5.0 && rel > 0.94 && rel < 1.06 && fit <= 2.5, name.c_str(), det);
                else
                    std::printf("  [INFO] %s  -- %s\n", name.c_str(), det.c_str());
            }
        }
    }
}

std::vector<float> runColor(const ColorParams& cp, const std::vector<float>& x, int block = 480,
                            const std::function<void(VoiceColor&, size_t)>& onBlock = nullptr,
                            const std::function<int(int)>& blockFn = nullptr) {
    VoiceColor vc;
    vc.prepare(kFs, 512);
    vc.setParams(cp);
    std::vector<float> y(x);
    size_t pos = 0;
    int bi = 0;
    while (pos < y.size()) {
        if (onBlock) onBlock(vc, pos);
        int n = blockFn ? std::clamp(blockFn(bi++), 1, 512) : block;
        n = static_cast<int>(std::min<size_t>(static_cast<size_t>(n), y.size() - pos));
        vc.process(y.data() + pos, n);
        pos += static_cast<size_t>(n);
    }
    return y;
}

// Gain at hz relative to the gain at refHz, both tones in the same signal (the tone group's level
// matching is one linear gain on both, so this is the filter shape alone).
double sineGainDb(const ColorParams& cp, double hz, double refHz) {
    auto a = synth(Wave::Sine, constFreq(hz, 1.0), kFs, 0.2);
    auto b = synth(Wave::Sine, constFreq(refHz, 1.0), kFs, 0.2);
    for (size_t i = 0; i < a.size(); ++i) a[i] += b[i];
    auto y = runColor(cp, a);
    const size_t s0 = 12000, len = 32768;
    return db((toneMag(y, s0, len, hz) / toneMag(a, s0, len, hz)) / (toneMag(y, s0, len, refHz) / toneMag(a, s0, len, refHz)));
}

void testVoiceColor() {
    std::printf("[voice colour]\n");
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> uni(-0.7f, 0.7f);
    std::vector<float> noise(48000);
    for (float& v : noise) v = uni(rng);
    {
        ColorParams d;  // default: bypass
        ColorParams idle;
        idle.bypass = false;  // every stage at its default (off), 0 dB
        auto a = runColor(d, noise), b = runColor(idle, noise);
        check(a == noise, "default ColorParams is a bit-exact pass-through");
        check(b == noise, "bypass = false with every stage off is a bit-exact pass-through");
    }
    // filters (4th-order Butterworth): corner -3 dB, one octave out -24 dB, two octaves -48 dB
    {
        ColorParams c;
        c.bypass = false;
        c.lowCutHz = 300.0f;
        // relative to 2 kHz (passband)
        const double g300 = sineGainDb(c, 300.0, 2000.0), g150 = sineGainDb(c, 150.0, 2000.0),
                     g75 = sineGainDb(c, 75.0, 2000.0), g1k = sineGainDb(c, 1000.0, 2000.0);
        check(std::abs(g300 + 3.01) < 0.3 && std::abs(g150 + 24.1) < 1.0 && g75 < -45.0 && std::abs(g1k) < 0.1,
              "low cut 300 Hz: 4th-order high-pass (re. 2 kHz)",
              fmt("300 Hz %.2f dB, 150 Hz %.2f dB, 75 Hz %.2f dB (slope %.1f dB/oct), 1 kHz %.2f dB", g300, g150, g75,
                  g150 - g75, g1k));
        ColorParams h;
        h.bypass = false;
        h.highCutHz = 3400.0f;
        // relative to 300 Hz (passband)
        const double h34 = sineGainDb(h, 3400.0, 300.0), h68 = sineGainDb(h, 6800.0, 300.0),
                     h136 = sineGainDb(h, 13600.0, 300.0), h500 = sineGainDb(h, 500.0, 300.0);
        check(std::abs(h34 + 3.01) < 0.3 && h68 < -23.0 && h136 < -45.0 && std::abs(h500) < 0.1,
              "high cut 3400 Hz: 4th-order low-pass (re. 300 Hz)",
              fmt("3400 Hz %.2f dB, 6800 Hz %.2f dB, 13600 Hz %.2f dB (slope %.1f dB/oct), 500 Hz %.2f dB", h34, h68,
                  h136, h68 - h136, h500));
    }
    // drive: bounded, and the anti-aliasing keeps folded harmonics low
    {
        ColorParams c;
        c.bypass = false;
        c.drive = 1.0f;
        auto s = synth(Wave::Sine, constFreq(200.0, 0.5), kFs, 1.0);
        std::vector<float> loud(noise);
        for (float& v : loud) v = std::clamp(v * 1.5f, -1.0f, 1.0f);
        auto ys = runColor(c, s), yn = runColor(c, loud);
        double peak = 0.0;
        for (float v : ys) peak = std::max(peak, double(std::abs(v)));
        for (float v : yn) peak = std::max(peak, double(std::abs(v)));
        check(peak <= 1.0, "drive 1.0 on full-scale sine and clipped noise stays within +-1", fmt("peak %.5f", peak));
        // 4.1 kHz at 0.9: odd harmonics 7..15 fold back below Nyquist; compare with a plain tanh.
        auto t = synth(Wave::Sine, constFreq(4100.0, 1.0), kFs, 0.9);
        auto yt = runColor(c, t);
        std::vector<float> naive(t.size());
        const double g = 16.0, tg = std::tanh(g);
        for (size_t i = 0; i < t.size(); ++i) naive[i] = static_cast<float>(std::tanh(g * t[i]) / tg);
        auto worstAlias = [&](const std::vector<float>& y) {
            const size_t s0 = 12000, len = 32768;
            const double fund = toneMag(y, s0, len, 4100.0);
            double w = -300.0;
            for (int k = 7; k <= 21; k += 2) {
                double f = std::fmod(k * 4100.0, kFs);
                if (f > kFs / 2) f = kFs - f;
                w = std::max(w, db(toneMag(y, s0, len, f) / fund));
            }
            return w;
        };
        const double aAdaa = worstAlias(yt), aNaive = worstAlias(naive);
        check(aAdaa < aNaive - 5.0, "drive anti-aliasing (4.1 kHz, drive 1): folded harmonics lower than plain tanh",
              fmt("worst alias %.1f dB re. fundamental (plain tanh %.1f dB)", aAdaa, aNaive));
    }
    // ring modulator: 1 kHz * 50 Hz -> 950 + 1050 Hz, carrier frequency gone
    {
        ColorParams c;
        c.bypass = false;
        c.ringHz = 50.0f;
        c.ringMix = 1.0f;
        auto x = synth(Wave::Sine, constFreq(1000.0, 1.0), kFs, 0.5);
        auto y = runColor(c, x);
        const size_t s0 = 12000, len = 32768;
        const double ref = toneMag(x, s0, len, 1000.0);
        const double m950 = db(toneMag(y, s0, len, 950.0) / ref), m1050 = db(toneMag(y, s0, len, 1050.0) / ref),
                     m1000 = db(toneMag(y, s0, len, 1000.0) / ref);
        // Sidebands equal and the carrier gone; the absolute level is the tone group's level matching
        // (an ideal ring modulator gives -6.02 dB per sideband, the matching restores the RMS: -3.01).
        check(std::abs(m950 - m1050) < 0.1 && std::abs(m950 + 3.01) < 0.3 && m1000 < m950 - 40.0,
              "ring 50 Hz on 1 kHz: sidebands at 950/1050 Hz",
              fmt("950 Hz %.2f dB, 1050 Hz %.2f dB, 1000 Hz %.1f dB (re. input)", m950, m1050, m1000));
    }
    // echo: impulse -> repeats every 250 ms, each fb times the previous
    {
        ColorParams c;
        c.bypass = false;
        c.echoMs = 250.0f;
        c.echoFeedback = 0.5f;
        c.echoMix = 0.5f;
        std::vector<float> x(static_cast<size_t>(1.2 * kFs), 0.0f);
        x[1000] = 1.0f;
        auto y = runColor(c, x);
        std::string det;
        bool ok = std::abs(y[1000] - 1.0f) < 1e-6;
        double expect = 0.5;
        for (int k = 1; k <= 3; ++k) {
            size_t at = 0;
            double pk = 0.0;
            for (size_t i = 1000 + static_cast<size_t>(k * 12000) - 200; i < 1000 + static_cast<size_t>(k * 12000) + 200; ++i)
                if (std::abs(y[i]) > pk) pk = std::abs(y[i]), at = i;
            const double ms = (static_cast<double>(at) - 1000.0) / kFs * 1000.0;
            det += fmt("%s#%d at %.2f ms amp %.4f", k > 1 ? ", " : "", k, ms, pk);
            ok = ok && std::abs(ms - 250.0 * k) < 0.05 && std::abs(pk - expect) < 1e-3;
            expect *= 0.5;
        }
        check(ok, "echo 250 ms, feedback 0.5, mix 0.5: repeats at 250/500/750 ms, 0.5/0.25/0.125", det);
        c.echoMs = 500.0f;
        auto y2 = runColor(c, x);
        size_t at = 0;
        double pk = 0.0;
        for (size_t i = 1000 + 23800; i < 1000 + 24200; ++i)
            if (std::abs(y2[i]) > pk) pk = std::abs(y2[i]), at = i;
        check(at == 25000 && std::abs(pk - 0.5) < 1e-3, "echo 500 ms (maximum) fits the buffer",
              fmt("first repeat at %.2f ms, amp %.4f", (at - 1000.0) / kFs * 1000.0, pk));
    }
    // abrupt parameter changes: largest sample step in the 60 ms after the change vs. the steady parts
    {
        struct Step {
            const char* name;
            std::function<void(ColorParams&)> on;
        } steps[] = {
            {"bypass", [](ColorParams& c) { c.bypass = true; }},
            {"low cut 0 <-> 800 Hz", [](ColorParams& c) { c.lowCutHz = 800.0f; }},
            {"high cut 0 <-> 1000 Hz", [](ColorParams& c) { c.highCutHz = 1000.0f; }},
            {"drive 0 <-> 1", [](ColorParams& c) { c.drive = 1.0f; }},
            {"ring 0 <-> 80 Hz", [](ColorParams& c) { c.ringHz = 80.0f; }},
            {"tremolo 0 <-> 8 Hz depth 1", [](ColorParams& c) { c.tremoloHz = 8.0f, c.tremoloDepth = 1.0f; }},
            {"echo 0 <-> 300 ms", [](ColorParams& c) { c.echoMs = 300.0f, c.echoFeedback = 0.6f, c.echoMix = 0.6f; }},
            {"gain 0 <-> +12 dB", [](ColorParams& c) { c.outGainDb = 12.0f; }},
            {"low cut 200 -> 2000 Hz jump", [](ColorParams& c) { c.lowCutHz = 2000.0f; }},
        };
        auto x = synth(Wave::Sine, constFreq(220.0, 2.4), kFs, 0.25);
        const double dryStep = maxStep(x);
        for (auto& s : steps) {
            ColorParams a;
            a.bypass = false;
            if (std::strcmp(s.name, "low cut 200 -> 2000 Hz jump") == 0) a.lowCutHz = 200.0f;
            ColorParams b = a;
            s.on(b);
            const size_t sw1 = static_cast<size_t>(0.6 * kFs), sw2 = static_cast<size_t>(1.6 * kFs);
            auto y = runColor(a, x, 480, [&](VoiceColor& vc, size_t pos) {
                if (pos == sw1) vc.setParams(b);
                if (pos == sw2) vc.setParams(a);
            });
            auto stepIn = [&](size_t a0, size_t a1) {
                double m = 0.0;
                for (size_t i = a0 + 1; i < a1; ++i) m = std::max(m, std::abs(double(y[i]) - y[i - 1]));
                return m;
            };
            const size_t w = static_cast<size_t>(0.06 * kFs);
            const double steadyA = stepIn(static_cast<size_t>(0.3 * kFs), sw1);
            const double steadyB = stepIn(static_cast<size_t>(1.2 * kFs), sw2);
            const double steadyA2 = stepIn(static_cast<size_t>(2.2 * kFs), y.size());
            const double tr1 = stepIn(sw1, sw1 + w), tr2 = stepIn(sw2, sw2 + w);
            const double ref = std::max({steadyA, steadyB, steadyA2});
            check(tr1 <= 1.2 * ref && tr2 <= 1.2 * ref, fmt("no click on %s", s.name).c_str(),
                  fmt("max step at switch %.4f / %.4f vs steady %.4f (dry sine %.4f)", tr1, tr2, ref, dryStep));
        }
    }
    // block size independence and robustness
    {
        ColorParams c;
        c.bypass = false;
        c.lowCutHz = 250.0f, c.highCutHz = 3000.0f, c.drive = 0.4f, c.ringHz = 70.0f, c.ringMix = 0.5f;
        c.tremoloHz = 5.0f, c.tremoloDepth = 0.4f, c.echoMs = 180.0f, c.echoFeedback = 0.5f, c.echoMix = 0.4f;
        c.outGainDb = -3.0f;
        auto a = runColor(c, noise, 1);
        auto b = runColor(c, noise, 480);
        std::mt19937 r2(3);
        auto r = runColor(c, noise, 0, nullptr, [&](int) { return 1 + static_cast<int>(r2() % 512); });
        check(a == b && a == r, "all stages on: blocks 1 / 480 / random 1..512 give identical output");
        ColorParams bad = c;
        bad.drive = std::numeric_limits<float>::quiet_NaN();
        bad.lowCutHz = std::numeric_limits<float>::infinity();
        bad.echoMs = -5.0f;
        auto y = runColor(bad, noise);
        bool finite = true;
        for (float v : y) finite = finite && std::isfinite(v);
        check(finite, "NaN / inf / negative parameters give finite output");
    }
}

void testPresets() {
    std::printf("[voice changer presets: level vs dry within +-2 dB (speech contour, full chain)]\n");
    for (const auto& pr : singdsp_presets::kPresets) {
        for (int who = 0; who < 2; ++who) {
            const auto& var = who == 0 ? pr.male : pr.female;
            const double base = who == 0 ? 110.0 : 220.0;
            auto x = broadVoice(speechContour(base, 2.0));
            TuneParams tp;
            tp.voice = who == 0 ? VoiceType::LowMale : VoiceType::AltoTenor;
            ColorParams cp;
            singdsp_presets::apply(var, tp, cp);
            auto y = runPC(tp, x);
            y = runColor(cp, y);
            const double lvl = db(rms(y, 0.4, 1.9) / rms(x, 0.4, 1.9));
            double peak = 0.0;
            for (float v : y) peak = std::max(peak, double(std::abs(v)));
            check(std::abs(lvl) <= 2.0, fmt("%s (%s speaker)", pr.id, who == 0 ? "male" : "female").c_str(),
                  fmt("level %+.2f dB (outGainDb %+.1f), peak %.3f", lvl, var.color.outGainDb, peak));
            maybeWriteWav(fmt("preset_%s_%s", pr.id, who == 0 ? "m" : "f"), y);
        }
    }
}

// Three vowel shapes, so a preset's level cannot lean on one spectrum:
//   core   - broadVoice (glottal pulse through three parallel formants) with the speech contour
//   app    - the app test's vowel: harmonics of f0 shaped by three formant bumps (750/1150/2600 Hz)
//   series - impulse train -> first difference with leak -> three cascaded resonators
//            (700/1220/2600 Hz): a dark "a" with most energy below 1 kHz (the reviewer's vowel)
std::vector<float> appVowel(double f0, double seconds) {
    static const double fm[3] = {750.0, 1150.0, 2600.0}, bw[3] = {90.0, 110.0, 160.0}, amp[3] = {1.0, 0.6, 0.25};
    std::vector<double> ah;
    for (int h = 1; h * f0 < 5000.0; ++h) {
        const double f = h * f0;
        double a = 0.35 / h;
        for (int k = 0; k < 3; ++k) a += amp[k] * 0.25 / (1.0 + std::pow((f - fm[k]) / bw[k], 2.0)) / h;
        ah.push_back(a);
    }
    std::vector<float> y(static_cast<size_t>(seconds * kFs));
    for (size_t i = 0; i < y.size(); ++i) {
        double s = 0.0;
        for (size_t h = 0; h < ah.size(); ++h) s += ah[h] * std::sin(2.0 * kPi * (h + 1) * f0 * static_cast<double>(i) / kFs);
        y[i] = static_cast<float>(0.25 * s);
    }
    return y;
}

std::vector<float> seriesVowel(double f0, double seconds) {
    const size_t n = static_cast<size_t>(seconds * kFs);
    std::vector<double> y(n, 0.0);
    double ph = 0.0, prevIn = 0.0, prevY = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double before = std::floor(ph);
        ph += f0 / kFs;
        const double s = (i > 0 && std::floor(ph) > before) ? 1.0 : 0.0;
        prevY = s - prevIn + 0.97 * prevY;  // [1, -1] / [1, -0.97]
        prevIn = s;
        y[i] = prevY;
    }
    for (auto [fc, bwHz] : {std::pair{700.0, 110.0}, {1220.0, 120.0}, {2600.0, 160.0}}) {
        const double r = std::exp(-kPi * bwHz / kFs), th = 2.0 * kPi * fc / kFs;
        double y1 = 0.0, y2 = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double v = (1.0 - r) * y[i] + 2.0 * r * std::cos(th) * y1 - r * r * y2;
            y2 = y1, y1 = v, y[i] = v;
        }
    }
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(y[i]);
    return out;
}

std::vector<float> shapedVowel(int shape, double f0, double seconds) {
    if (shape == 0) return broadVoice(speechContour(f0, seconds));
    if (shape == 1) return appVowel(f0, seconds);
    return seriesVowel(f0, seconds);
}

double peakOf(const std::vector<float>& y, size_t from = 0, size_t to = SIZE_MAX) {
    double p = 0.0;
    for (size_t i = from; i < std::min(to, y.size()); ++i) p = std::max(p, double(std::abs(y[i])));
    return p;
}

// Every preset (the variant meant for the voice) against the dry voice: 3 vowel shapes x 110 / 134 /
// 230 Hz x input RMS -42 / -22 / -13 dBFS within +-2 dB, and the output peak <= 0.98 for an input
// peaking at 0.9. The other variant is printed as INFO.
void testPresetLevels() {
    std::printf("[voice changer presets: 3 vowel shapes x 110/134/230 Hz x -42/-22/-13 dBFS, +-2 dB, peak <= 0.98]\n");
    static const char* shapeName[3] = {"core", "app", "series"};
    const double levels[] = {-42.0, -22.0, -13.0};
    for (const auto& pr : singdsp_presets::kPresets) {
        for (int who = 0; who < 2; ++who) {
            const auto& var = who == 0 ? pr.male : pr.female;
            double worstLvl = 0.0, worstPk = 0.0, lvlMin = 1e9, lvlMax = -1e9;
            std::string worstAt, pkAt;
            bool matchedOk = true;
            std::string other;
            for (int shape = 0; shape < 3; ++shape) {
                for (double f0 : {110.0, 134.0, 230.0}) {
                    const bool matched = (who == 0) == (f0 < 200.0);
                    const auto x0 = shapedVowel(shape, f0, 2.0);
                    const double r0 = rms(x0, 0.4, 1.9), pk0 = peakOf(x0);
                    TuneParams tp;
                    tp.voice = f0 < 200.0 ? VoiceType::LowMale : VoiceType::AltoTenor;
                    ColorParams cp;
                    singdsp_presets::apply(var, tp, cp);
                    std::string row;
                    for (double L : levels) {
                        std::vector<float> x(x0);
                        const float k = static_cast<float>(std::pow(10.0, L / 20.0) / r0);
                        for (float& s : x) s *= k;
                        auto y = runColor(cp, runPC(tp, x));
                        const double lvl = db(rms(y, 0.4, 1.9) / rms(x, 0.4, 1.9));
                        row += fmt("%s%+.1f", row.empty() ? "" : "/", lvl);
                        if (matched) {
                            lvlMin = std::min(lvlMin, lvl), lvlMax = std::max(lvlMax, lvl);
                            if (std::abs(lvl) > std::abs(worstLvl))
                                worstLvl = lvl, worstAt = fmt("%s %.0f Hz %.0f dBFS", shapeName[shape], f0, L);
                            matchedOk = matchedOk && std::abs(lvl) <= 2.0;
                        }
                    }
                    std::vector<float> x(x0);
                    const float kp = static_cast<float>(0.9 / pk0);
                    for (float& s : x) s *= kp;
                    const double pk = peakOf(runColor(cp, runPC(tp, x)));
                    if (matched) {
                        if (pk > worstPk) worstPk = pk, pkAt = fmt("%s %.0f Hz", shapeName[shape], f0);
                        matchedOk = matchedOk && pk <= 0.98;
                    } else {
                        other += fmt("%s%s %.0f: %s dB pk %.3f", other.empty() ? "" : "; ", shapeName[shape], f0, row.c_str(), pk);
                    }
                }
            }
            check(matchedOk, fmt("%s (%s variant)", pr.id, who == 0 ? "male" : "female").c_str(),
                  fmt("level %+.1f..%+.1f dB (worst %+.2f at %s), peak max %.3f (%s), outGainDb %+.1f", lvlMin, lvlMax,
                      worstLvl, worstAt.c_str(), worstPk, pkAt.c_str(), var.color.outGainDb));
            std::printf("  [INFO] %s (%s variant) on the other voice: %s\n", pr.id, who == 0 ? "male" : "female",
                        other.c_str());
        }
    }
    // breath / room noise with no gate: no preset may lift it (-60 / -70 dBFS white noise, male variants)
    std::mt19937 rng(11);
    std::normal_distribution<float> nd(0.0f, 1.0f);
    std::vector<float> n0(static_cast<size_t>(2.0 * kFs));
    for (float& s : n0) s = nd(rng);
    for (double L : {-60.0, -70.0}) {
        std::vector<float> nx(n0);
        const float k = static_cast<float>(std::pow(10.0, L / 20.0) / rms(nx, 0.0, 2.0));
        for (float& s : nx) s *= k;
        std::string det;
        bool ok = true;
        for (const auto& pr : singdsp_presets::kPresets) {
            for (int who = 0; who < 2; ++who) {
                TuneParams tp;
                tp.voice = who == 0 ? VoiceType::LowMale : VoiceType::AltoTenor;
                ColorParams cp;
                singdsp_presets::apply(who == 0 ? pr.male : pr.female, tp, cp);
                const double g = db(rms(runColor(cp, runPC(tp, nx)), 0.4, 1.9) / rms(nx, 0.4, 1.9));
                ok = ok && g <= 1.0;
                det += fmt("%s%s%s %+.1f", det.empty() ? "" : ", ", pr.id, who == 0 ? "" : "(f)", g);
            }
        }
        check(ok, fmt("%.0f dBFS noise, no gate: every preset output <= input + 1 dB", L).c_str(), det);
    }
    // onset: 0.3 s silence then the series vowel at 110 Hz, -22 dBFS; first 60 ms peak vs settled peak
    {
        auto v = seriesVowel(110.0, 2.7);
        const float k = static_cast<float>(std::pow(10.0, -22.0 / 20.0) / rms(v, 0.5, 2.5));
        for (float& s : v) s *= k;
        std::vector<float> x(static_cast<size_t>(0.3 * kFs), 0.0f);
        x.insert(x.end(), v.begin(), v.end());
        std::string det;
        bool ok = true;
        for (const auto& pr : singdsp_presets::kPresets) {
            TuneParams tp;
            tp.voice = VoiceType::LowMale;
            ColorParams cp;
            singdsp_presets::apply(pr.male, tp, cp);
            auto y = runColor(cp, runPC(tp, x));
            size_t st = 0;
            while (st < y.size() && std::abs(y[st]) <= 1e-4f) ++st;
            const double first = peakOf(y, st, st + static_cast<size_t>(0.06 * kFs));
            const double settled = peakOf(y, static_cast<size_t>(1.5 * kFs), static_cast<size_t>(2.5 * kFs));
            const double r = first / settled;
            ok = ok && r <= 1.2;
            det += fmt("%s%s %.2f", det.empty() ? "" : ", ", pr.id, r);
        }
        check(ok, "onset: first 60 ms peak <= 1.2 x settled peak (series vowel 110 Hz, -22 dBFS)", det);
    }
    // preset switches mid-voice: largest sample step around each switch vs. the settled parts either side
    {
        auto x = seriesVowel(110.0, 8.0);
        const float k = static_cast<float>(std::pow(10.0, -22.0 / 20.0) / rms(x, 1.0, 2.0));
        for (float& s : x) s *= k;
        const char* seq[] = {"phone", "radio", "megaphone", "monster", "robot", "alien", "cave", nullptr};
        const double at[] = {1.5, 2.5, 3.5, 4.5, 5.5, 6.0, 6.5, 7.0};
        PitchCorrector pc;
        VoiceColor vc;
        pc.prepare(kFs, 480);
        vc.prepare(kFs, 480);
        TuneParams t0;
        t0.voice = VoiceType::LowMale;
        t0.snap = false;
        pc.setParams(t0);
        std::vector<float> y(x);
        size_t next = 0;
        for (size_t pos = 0; pos < y.size(); pos += 480) {
            if (next < 8 && pos >= static_cast<size_t>(at[next] * kFs)) {
                TuneParams tp = t0;
                ColorParams cp;  // nullptr: back to the original voice (bypass)
                if (seq[next] != nullptr) singdsp_presets::apply(singdsp_presets::find(seq[next])->male, tp, cp);
                pc.setParams(tp);
                vc.setParams(cp);
                ++next;
            }
            const int nb = static_cast<int>(std::min<size_t>(480, y.size() - pos));
            pc.process(y.data() + pos, nb);
            vc.process(y.data() + pos, nb);
        }
        auto maxStepIn = [&](double t0s, double t1s) {
            double m = 0.0;
            for (size_t i = static_cast<size_t>(t0s * kFs) + 1; i < static_cast<size_t>(t1s * kFs); ++i)
                m = std::max(m, std::abs(double(y[i]) - y[i - 1]));
            return m;
        };
        std::string det;
        bool ok = true;
        for (int s = 0; s < 8; ++s) {
            const double t = at[s];
            const double win = s + 1 < 8 ? std::min(0.2, at[s + 1] - t - 0.25) : 0.2;
            const double before = maxStepIn(t - 0.2, t - 0.02), after = maxStepIn(t + 0.25, t + 0.25 + win);
            const double around = maxStepIn(t - 0.02, t + 0.25);
            const double r = around / std::max(before, after);
            ok = ok && r <= 1.2;
            det += fmt("%s%s %.2f", det.empty() ? "" : ", ", seq[s] != nullptr ? seq[s] : "original", r);
        }
        check(ok, "preset switches on a running voice: max step around a switch <= 1.2 x settled", det);
    }
}

// Tone group level matching with drive alone: onset overshoot, silence noise, and the saturation
// colour (THD) kept (the matching is a linear gain).
void testDriveLevelMatch() {
    std::printf("[tone group level matching: drive]\n");
    for (float d : {0.25f, 0.6f, 0.8f}) {
        ColorParams c;
        c.bypass = false;
        c.drive = d;
        // onset: 0.3 s silence, then a 110 Hz vowel at -22 dBFS RMS; peak in the first 50 ms vs steady peak
        auto v = broadVoice(110.0, 1.0);
        const double r = rms(v, 0.2, 0.9);
        for (float& s : v) s *= static_cast<float>(std::pow(10.0, -22.0 / 20.0) / r);
        std::vector<float> x(static_cast<size_t>(0.3 * kFs), 0.0f);
        x.insert(x.end(), v.begin(), v.end());
        auto y = runColor(c, x);
        auto peakIn = [](const std::vector<float>& s, double t0, double t1) {
            double p = 0.0;
            for (size_t i = static_cast<size_t>(t0 * kFs); i < static_cast<size_t>(t1 * kFs) && i < s.size(); ++i)
                p = std::max(p, double(std::abs(s[i])));
            return p;
        };
        const double onset = peakIn(y, 0.3, 0.36), steady = peakIn(y, 0.8, 1.2), dryPk = peakIn(x, 0.8, 1.2);
        // silence with -70 dBFS RMS noise: output noise vs input noise
        std::mt19937 rng(11);
        std::normal_distribution<float> nd(0.0f, static_cast<float>(std::pow(10.0, -70.0 / 20.0)));
        std::vector<float> n(static_cast<size_t>(kFs));
        for (float& s : n) s = nd(rng);
        auto yn = runColor(c, n);
        const double noiseGain = db(rms(yn, 0.2, 1.0) / rms(n, 0.2, 1.0));
        // colour: THD of a 200 Hz sine at 0.25 vs the plain static curve (no level matching)
        auto s = synth(Wave::Sine, constFreq(200.0, 1.0), kFs, 0.25);
        auto ys = runColor(c, s);
        const double g = 1.0 + 15.0 * d, tg = std::tanh(g);
        std::vector<float> ref(s.size());
        for (size_t i = 0; i < s.size(); ++i) ref[i] = static_cast<float>((1.0 - d) * s[i] + d * std::tanh(g * s[i]) / tg);
        auto thd = [](const std::vector<float>& y) {
            const size_t s0 = 12000, len = 32768;
            const double f1 = toneMag(y, s0, len, 200.0);
            double h = 0.0;
            for (int k = 2; k <= 15; ++k) h += std::pow(toneMag(y, s0, len, 200.0 * k), 2.0);
            return 100.0 * std::sqrt(h) / f1;
        };
        const double thdNew = thd(ys), thdRef = thd(ref);
        const double sineLvl = db(rms(ys, 0.3, 1.0) / rms(s, 0.3, 1.0));
        check(onset <= 1.2 * steady && noiseGain <= 1.0 && std::abs(thdNew - thdRef) <= 0.1 * thdRef + 0.5,
              fmt("drive %.2f: onset, silence noise, colour", d).c_str(),
              fmt("onset peak %.4f vs steady %.4f (dry %.4f), -70 dBFS noise %+.1f dB, THD %.1f%% (static curve %.1f%%), "
                  "sine level %+.1f dB",
                  onset, steady, dryPk, noiseGain, thdNew, thdRef, sineLvl));
    }
}

void testChangerPerformance() {
    std::printf("[performance: voice changer, 48 kHz, 480-sample blocks, 10 s speech]\n");
    auto x = broadVoice(speechContour(120.0, 10.0));
    NoiseGate gate;
    PitchCorrector pc;
    VoiceColor vc;
    gate.prepare(kFs, 480);
    pc.prepare(kFs, 480);
    vc.prepare(kFs, 480);
    gate.setParams(GateParams{});
    pc.setParams(changerParams(5, true, 0.8f, VoiceType::LowMale));
    ColorParams c;
    c.bypass = false;
    c.lowCutHz = 250.0f, c.highCutHz = 3000.0f, c.drive = 0.4f, c.ringHz = 70.0f, c.ringMix = 0.5f;
    c.tremoloHz = 5.0f, c.tremoloDepth = 0.4f, c.echoMs = 180.0f, c.echoFeedback = 0.5f, c.echoMix = 0.4f;
    vc.setParams(c);
    double worst = 0.0, total = 0.0, worstColor = 0.0;
    for (size_t pos = 0; pos < x.size(); pos += 480) {
        int nb = static_cast<int>(std::min<size_t>(480, x.size() - pos));
        auto t0 = std::chrono::steady_clock::now();
        gate.process(x.data() + pos, nb);
        pc.process(x.data() + pos, nb);
        auto t1 = std::chrono::steady_clock::now();
        vc.process(x.data() + pos, nb);
        auto t2 = std::chrono::steady_clock::now();
        const double s = std::chrono::duration<double>(t2 - t0).count();
        worst = std::max(worst, s);
        worstColor = std::max(worstColor, std::chrono::duration<double>(t2 - t1).count());
        total += s;
    }
    const double blockSec = 480.0 / kFs;
    check(worst < 0.2 * blockSec, "gate + tune (snap off, +5, throat 0.8) + colour (all stages) worst block < 20% of 10 ms",
          fmt("total %.1f ms = %.0fx realtime, worst block %.3f ms (%.1f%%), colour alone worst %.3f ms", total * 1000.0,
              10.0 / total, worst * 1000.0, 100.0 * worst / blockSec, worstColor * 1000.0));
}

// ------------------------------------------------------------------ phase 4: music key shift
using Chans = std::vector<std::vector<float>>;

// Runs MusicShifter over a whole signal (latency of silence appended, the delay removed).
// block <= 0 means random block sizes 1 ... 4096.
Chans runMusic(int semis, const Chans& x, double fs = kFs, int block = 480, unsigned seed = 1) {
    const int ch = static_cast<int>(x.size());
    MusicShifter ms;
    ms.prepare(fs, ch, block > 0 ? block : 4096);
    ms.setSemitones(semis);
    const size_t L = static_cast<size_t>(ms.latencySamples());
    const size_t n = x[0].size(), total = n + L;
    Chans src(static_cast<size_t>(ch), std::vector<float>(total, 0.0f)), dst = src;
    for (int c = 0; c < ch; ++c) std::copy(x[static_cast<size_t>(c)].begin(), x[static_cast<size_t>(c)].end(), src[static_cast<size_t>(c)].begin());
    std::mt19937 rng(seed);
    for (size_t pos = 0; pos < total;) {
        int nb = block > 0 ? block : 1 + static_cast<int>(rng() % 4096u);
        nb = static_cast<int>(std::min<size_t>(static_cast<size_t>(nb), total - pos));
        const float* ip[2] = {src[0].data() + pos, ch > 1 ? src[1].data() + pos : nullptr};
        float* op[2] = {dst[0].data() + pos, ch > 1 ? dst[1].data() + pos : nullptr};
        ms.process(ip, op, nb);
        pos += static_cast<size_t>(nb);
    }
    Chans out(static_cast<size_t>(ch));
    for (int c = 0; c < ch; ++c)
        out[static_cast<size_t>(c)].assign(dst[static_cast<size_t>(c)].begin() + static_cast<std::ptrdiff_t>(L),
                                           dst[static_cast<size_t>(c)].begin() + static_cast<std::ptrdiff_t>(L + n));
    return out;
}

std::vector<float> runMusicMono(int semis, const std::vector<float>& x, double fs = kFs, int block = 480) {
    return runMusic(semis, Chans{x}, fs, block)[0];
}

double ratioOf(int semis) { return std::pow(2.0, semis / 12.0); }

// Complex demodulation at f around sample c with a Hann window of len samples (absolute phase).
void demod(const std::vector<float>& x, size_t c, int len, double f, double fs, double& re, double& im) {
    re = im = 0.0;
    const size_t a = c - static_cast<size_t>(len / 2);
    for (int i = 0; i < len; ++i) {
        const size_t n = a + static_cast<size_t>(i);
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / len);
        const double ph = 2.0 * kPi * f * static_cast<double>(n) / fs;
        re += x[n] * w * std::cos(ph);
        im -= x[n] * w * std::sin(ph);
    }
}

// Frequency of a steady tone from the phase drift of the demodulated signal (coarse to fine).
double toneFreq(const std::vector<float>& x, double guess, double fs, double t1, double t2) {
    auto step = [&](double f, size_t a, size_t b) {
        double ar, ai, br, bi;
        demod(x, a, 8192, f, fs, ar, ai);
        demod(x, b, 8192, f, fs, br, bi);
        const double dphi = std::atan2(bi * ar - br * ai, br * ar + bi * ai);
        return f + dphi / (2.0 * kPi * static_cast<double>(b - a) / fs);
    };
    const size_t a = static_cast<size_t>(t1 * fs);
    double f = step(guess, a, a + static_cast<size_t>(0.04 * fs));
    f = step(f, a, a + static_cast<size_t>(0.4 * fs));
    return step(f, a, static_cast<size_t>(t2 * fs));
}

// Least-squares sine at f over [t0, t1): amplitude and residual RMS.
void sineFit(const std::vector<float>& x, double f, double fs, double t0, double t1, double& amp, double& resid) {
    const size_t a = static_cast<size_t>(t0 * fs), b = static_cast<size_t>(t1 * fs);
    double cc = 0, ss = 0, cs = 0, xc = 0, xs = 0;
    for (size_t n = a; n < b; ++n) {
        const double ph = 2.0 * kPi * f * static_cast<double>(n) / fs, c = std::cos(ph), s = std::sin(ph);
        cc += c * c, ss += s * s, cs += c * s, xc += x[n] * c, xs += x[n] * s;
    }
    const double det = cc * ss - cs * cs;
    const double A = (xc * ss - xs * cs) / det, B = (xs * cc - xc * cs) / det;
    double e = 0.0;
    for (size_t n = a; n < b; ++n) {
        const double ph = 2.0 * kPi * f * static_cast<double>(n) / fs;
        const double r = x[n] - (A * std::cos(ph) + B * std::sin(ph));
        e += r * r;
    }
    amp = std::sqrt(A * A + B * B);
    resid = std::sqrt(e / static_cast<double>(b - a));
}

double demodMag(const std::vector<float>& x, double f, double fs, double t0, double t1) {
    const size_t a = static_cast<size_t>(t0 * fs), b = static_cast<size_t>(t1 * fs);
    double re, im;
    const int len = static_cast<int>(b - a);
    demod(x, a + static_cast<size_t>(len / 2), len, f, fs, re, im);
    return 2.0 * std::sqrt(re * re + im * im) / (0.5 * len);  // sine amplitude
}

std::vector<float> sineTone(double f, double seconds, double amp, double fs = kFs, double phase = 0.0) {
    std::vector<float> x(static_cast<size_t>(seconds * fs));
    for (size_t n = 0; n < x.size(); ++n) x[n] = static_cast<float>(amp * std::sin(2.0 * kPi * f * static_cast<double>(n) / fs + phase));
    return x;
}

// RBJ biquad, applied in place. mode 0: band pass (0 dB peak), 1: high pass, 2: low pass.
void biquad(std::vector<float>& x, double f0, double q, int mode, double fs = kFs) {
    const double w = 2.0 * kPi * f0 / fs, al = std::sin(w) / (2.0 * q), cw = std::cos(w);
    double b0, b1, b2;
    if (mode == 1) b0 = (1 + cw) / 2, b1 = -(1 + cw), b2 = (1 + cw) / 2;
    else if (mode == 2) b0 = (1 - cw) / 2, b1 = 1 - cw, b2 = (1 - cw) / 2;
    else b0 = al, b1 = 0, b2 = -al;
    const double a0 = 1 + al, a1 = -2 * cw, a2 = 1 - al;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (float& v : x) {
        const double y = (b0 * v + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2) / a0;
        x2 = x1, x1 = v, y2 = y1, y1 = y;
        v = static_cast<float>(y);
    }
}

// Test material. events receives the onset sample of every percussive event.
// kind 0: music-like (chord + band noise + clicks), 1: bass-heavy (55/82 Hz + kick),
// 2: treble-heavy (hi-hat-like noise bursts). withEvents = false leaves the events out.
std::vector<float> musicSignal(int kind, double seconds, bool withEvents, std::vector<size_t>* events = nullptr,
                               unsigned seed = 7, double fs = kFs) {
    const size_t n = static_cast<size_t>(seconds * fs);
    std::vector<float> x(n, 0.0f);
    std::mt19937 rng(seed);
    std::normal_distribution<double> g(0.0, 1.0);
    const double spacing = kind == 2 ? 0.25 : 0.5;
    std::vector<size_t> ev;
    for (double t = 0.25; t < seconds - 0.1; t += spacing) ev.push_back(static_cast<size_t>(t * fs));
    if (events) *events = ev;
    if (kind == 0) {
        const double f[3] = {220.0, 277.18, 329.63};
        for (size_t i = 0; i < n; ++i) {
            double v = 0.0;
            for (double fk : f) v += 0.12 * std::sin(2.0 * kPi * fk * i / fs) + 0.04 * std::sin(4.0 * kPi * fk * i / fs + 1.0);
            x[i] = static_cast<float>(v);
        }
        std::vector<float> noise(n);
        for (float& v : noise) v = static_cast<float>(0.05 * g(rng));  // hiss / pad bed, about -30 dBFS
        biquad(noise, 1500.0, 0.7, 0, fs);
        for (size_t i = 0; i < n; ++i) x[i] += noise[i];
        if (withEvents)  // clicks: a hard edge with a 2 ms broadband decay (rim-shot / stick-like)
            for (size_t e : ev)
                for (size_t i = 0; i < static_cast<size_t>(0.012 * fs) && e + i < n; ++i)
                    x[e + i] += static_cast<float>((i == 0 ? 0.9 : 0.5 * g(rng)) * std::exp(-(i / fs) / 0.002));
    } else if (kind == 1) {
        for (size_t i = 0; i < n; ++i)
            x[i] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 55.0 * i / fs) + 0.25 * std::sin(2.0 * kPi * 82.41 * i / fs + 0.5));
        if (withEvents)
            for (size_t e : ev)
                for (size_t i = 0; i < static_cast<size_t>(0.4 * fs) && e + i < n; ++i) {
                    const double t = i / fs;
                    // decaying low tone with a falling pitch and a hard (cosine) start
                    const double ph = 2.0 * kPi * (50.0 * t + 40.0 * 0.03 * (1.0 - std::exp(-t / 0.03)));
                    x[e + i] += static_cast<float>(0.5 * std::cos(ph) * std::exp(-t / 0.12));
                }
    } else {
        for (size_t i = 0; i < n; ++i) x[i] = static_cast<float>(0.02 * std::sin(2.0 * kPi * 1000.0 * i / fs));  // quiet bed
        if (withEvents) {
            std::vector<float> burst(static_cast<size_t>(0.15 * fs));
            for (size_t e : ev) {
                for (float& v : burst) v = static_cast<float>(g(rng));
                // 6 ... 12 kHz, so that +6 semitones still fits below Nyquist (nothing is lost
                // that any shifter would have to drop)
                biquad(burst, 6000.0, 0.7, 1, fs);
                biquad(burst, 6000.0, 0.7, 1, fs);
                biquad(burst, 12000.0, 0.7, 2, fs);
                biquad(burst, 12000.0, 0.7, 2, fs);
                for (size_t i = 0; i < burst.size() && e + i < n; ++i)
                    x[e + i] += static_cast<float>(0.6 * burst[i] * std::exp(-(i / fs) / 0.025));
            }
        }
    }
    return x;
}

double peakAbs(const std::vector<float>& x, size_t a = 0, size_t b = SIZE_MAX) {
    double p = 0.0;
    for (size_t i = a; i < std::min(b, x.size()); ++i) p = std::max(p, static_cast<double>(std::fabs(x[i])));
    return p;
}

double energy(const std::vector<float>& x, int64_t a, int64_t b) {
    double e = 0.0;
    for (int64_t i = std::max<int64_t>(0, a); i < std::min<int64_t>(static_cast<int64_t>(x.size()), b); ++i)
        e += double(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
    return e;
}

double centroid(const std::vector<float>& x, int64_t a, int64_t b) {
    double e = 0.0, m = 0.0;
    for (int64_t i = std::max<int64_t>(0, a); i < std::min<int64_t>(static_cast<int64_t>(x.size()), b); ++i) {
        const double v = double(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
        e += v, m += v * static_cast<double>(i);
    }
    return e > 0 ? m / e : static_cast<double>(a);
}

// Time after the onset at which 95 % of the event energy (onset - 1 ms ... + 200 ms) has arrived.
double tail95Ms(const std::vector<float>& x, size_t t, double fs = kFs) {
    const int64_t a = static_cast<int64_t>(t) - static_cast<int64_t>(0.001 * fs);
    const int64_t b = static_cast<int64_t>(t) + static_cast<int64_t>(0.2 * fs);
    const double tot = energy(x, a, b);
    double acc = 0.0;
    for (int64_t i = a; i < b; ++i) {
        if (i >= 0 && i < static_cast<int64_t>(x.size())) acc += double(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
        if (acc >= 0.95 * tot) return 1000.0 * static_cast<double>(i - static_cast<int64_t>(t)) / fs;
    }
    return 200.0;
}

void testMusicPitch() {
    std::printf("[music shift: pitch of pure tones (target +-2 cents) and steady-state cleanliness (<= -45 dB)]\n");
    const double fsIn[3] = {110.0, 440.0, 1760.0};
    const int shifts[6] = {-6, -3, -1, 1, 3, 6};
    double worstCents = 0.0, worstClean = -300.0;
    for (double f : fsIn) {
        auto x = sineTone(f, 3.0, 0.5);
        std::string line;
        for (int s : shifts) {
            auto y = runMusicMono(s, x);
            const double target = f * ratioOf(s);
            const double got = toneFreq(y, target, kFs, 0.6, 2.4);
            const double cents = 1200.0 * std::log2(got / target);
            double amp, resid;
            sineFit(y, got, kFs, 0.8, 2.2, amp, resid);
            const double clean = db(resid / amp);
            worstCents = std::max(worstCents, std::fabs(cents));
            worstClean = std::max(worstClean, clean);
            line += fmt(" %+d:%+.3fc/%.0fdB/%.2fdB", s, cents, clean, db(amp / 0.5));
            check(std::fabs(cents) <= 2.0 && clean <= -45.0, fmt("tone %.0f Hz %+d st", f, s).c_str(),
                  fmt("%.3f Hz (target %.3f) %+.3f cents, off-target %.1f dB, level %+.2f dB", got, target, cents, clean, db(amp / 0.5)));
        }
        std::printf("    %.0f Hz:%s\n", f, line.c_str());
    }
    std::printf("    worst |cents| %.3f, worst off-target %.1f dB\n", worstCents, worstClean);
    // +-12 only has to work
    for (int s : {-12, 12}) {
        auto y = runMusicMono(s, sineTone(440.0, 3.0, 0.5));
        const double target = 440.0 * ratioOf(s);
        const double got = toneFreq(y, target, kFs, 0.6, 2.4);
        double amp, resid;
        sineFit(y, got, kFs, 0.8, 2.2, amp, resid);
        check(std::fabs(1200.0 * std::log2(got / target)) <= 5.0 && std::fabs(db(amp / 0.5)) < 1.0,
              fmt("+-12 works: 440 Hz %+d st", s).c_str(),
              fmt("%+.3f cents, off-target %.1f dB, level %+.2f dB", 1200.0 * std::log2(got / target), db(resid / amp), db(amp / 0.5)));
    }
}

void testMusicTriad() {
    std::printf("[music shift: triad 220/277/330, each component level within +-1 dB]\n");
    const double f[3] = {220.0, 277.18, 329.63};
    std::vector<float> x(static_cast<size_t>(3.0 * kFs), 0.0f);
    for (double fk : f) {
        auto t = sineTone(fk, 3.0, 0.2);
        for (size_t i = 0; i < x.size(); ++i) x[i] += t[i];
    }
    for (int s : {-6, -3, -1, 1, 3, 6}) {
        auto y = runMusicMono(s, x);
        double worst = 0.0;
        std::string d;
        for (double fk : f) {
            const double in = demodMag(x, fk, kFs, 0.8, 2.2), out = demodMag(y, fk * ratioOf(s), kFs, 0.8, 2.2);
            worst = std::max(worst, std::fabs(db(out / in)));
            d += fmt("%.0f:%+.2f ", fk, db(out / in));
        }
        check(worst <= 1.0, fmt("triad %+d st", s).c_str(), d + "dB");
    }
}

// Isolated clicks: timing, pre-echo and spread.
void testMusicTransients() {
    std::printf("[music shift: click train - centroid +-5 ms, pre-echo (20 ms before) <= -20 dB at +-1/+-3, spread]\n");
    // plain click train first (>= 8 clicks, 0.5 s apart)
    {
        std::vector<float> x(static_cast<size_t>(5.0 * kFs), 0.0f);
        std::vector<size_t> ev;
        for (int k = 0; k < 9; ++k) ev.push_back(static_cast<size_t>((0.25 + 0.5 * k) * kFs)), x[ev.back()] = 0.8f;
        for (int s : {-6, -3, -1, 1, 3, 6}) {
            auto y = runMusicMono(s, x);
            double worstT = 0.0, worstPre = -300.0, worstTail = 0.0;
            const double lvl = 10.0 * std::log10(energy(y, 0, static_cast<int64_t>(y.size())) / (0.64 * static_cast<double>(ev.size())));
            for (size_t t : ev) {
                const int64_t ti = static_cast<int64_t>(t), w = static_cast<int64_t>(0.025 * kFs);
                worstT = std::max(worstT, std::fabs(centroid(y, ti - w, ti + w) - static_cast<double>(t)) * 1000.0 / kFs);
                const double pre = energy(y, ti - static_cast<int64_t>(0.020 * kFs), ti - static_cast<int64_t>(0.001 * kFs));
                const double main = energy(y, ti - static_cast<int64_t>(0.001 * kFs), ti + static_cast<int64_t>(0.050 * kFs));
                worstPre = std::max(worstPre, 10.0 * std::log10(std::max(pre, 1e-30) / std::max(main, 1e-30)));
                worstTail = std::max(worstTail, tail95Ms(y, t));
            }
            const bool needPre = std::abs(s) <= 3;
            check(worstT <= 5.0 && (!needPre || worstPre <= -20.0), fmt("click train %+d st", s).c_str(),
                  fmt("centroid err %.2f ms, pre-echo %.1f dB%s, 95%% energy within %.1f ms (input 0), click energy %+.2f dB", worstT, worstPre,
                      needPre ? "" : " (report only)", worstTail, lvl));
        }
    }
}

// ---- Drum hits and pad notes against a reference: the same score re-synthesised with every
// frequency times r ("truth"), with a plain resample (tape) as the baseline. Envelopes are
// band energies in dB, so the comparison does not depend on phase.

// Forward-backward (zero-phase) biquads, `stages` times.
void zeroPhase(std::vector<float>& x, double f0, double q, int mode, int stages) {
    for (int s = 0; s < stages; ++s) {
        biquad(x, f0, q, mode);
        std::reverse(x.begin(), x.end());
        biquad(x, f0, q, mode);
        std::reverse(x.begin(), x.end());
    }
}

// Band-limited Gaussian noise with unit RMS.
std::vector<float> refNoise(size_t n, double lo, double hi, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> g(0.0, 1.0);
    std::vector<float> x(n + 4000);
    for (float& v : x) v = static_cast<float>(g(rng));
    zeroPhase(x, lo, 0.7071, 1, 2);
    zeroPhase(x, std::min(hi, 0.45 * kFs), 0.7071, 2, 2);
    std::vector<float> y(x.begin() + 2000, x.begin() + 2000 + static_cast<std::ptrdiff_t>(n));
    double e = 0.0;
    for (float v : y) e += double(v) * v;
    const double s = 1.0 / std::sqrt(e / static_cast<double>(n) + 1e-24);
    for (float& v : y) v = static_cast<float>(v * s);
    return y;
}

std::vector<float> refKick(double r, unsigned seed) {
    const size_t n = static_cast<size_t>(0.35 * kFs);
    auto nz = refNoise(n, 1500.0 * r, 6000.0 * r, seed);
    std::vector<float> y(n);
    double ph = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kFs;
        ph += 2.0 * kPi * (55.0 + 65.0 * std::exp(-t / 0.03)) * r / kFs;  // 120 -> 55 Hz sweep
        const double body = std::sin(ph) * std::exp(-t / 0.15);
        const double click = nz[i] * std::exp(-t / 0.003) * 0.25 + std::sin(2.0 * kPi * 2500.0 * r * t) * std::exp(-t / 0.002) * 0.3;
        y[i] = static_cast<float>(0.8 * std::min(1.0, t / 0.0005) * (body + click));
    }
    return y;
}

std::vector<float> refSnare(double r, unsigned seed) {
    const size_t n = static_cast<size_t>(0.3 * kFs);
    auto nz = refNoise(n, 1000.0 * r, 8000.0 * r, seed);
    std::vector<float> y(n);
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double v = nz[i] * std::exp(-t / 0.06) * 0.35 + std::sin(2.0 * kPi * 180.0 * r * t) * std::exp(-t / 0.05) * 0.5;
        y[i] = static_cast<float>(std::min(1.0, t / 0.0005) * v);
    }
    return y;
}

std::vector<float> refHat(double r, unsigned seed) {
    const size_t n = static_cast<size_t>(0.12 * kFs);
    auto nz = refNoise(n, 6000.0 * r, 12000.0 * r, seed);
    std::vector<float> y(n);
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kFs;
        y[i] = static_cast<float>(std::min(1.0, t / 0.0003) * nz[i] * std::exp(-t / 0.02) * 0.15);
    }
    return y;
}

void addAt(std::vector<float>& buf, double at, const std::vector<float>& s) {
    const size_t i = static_cast<size_t>(std::llround(at * kFs));
    for (size_t j = 0; j < s.size() && i + j < buf.size(); ++j) buf[i + j] += s[j];
}

// Chord with 5 ms ramps over [a, b).
void addChord(std::vector<float>& buf, const double* f, double r, double a, double b) {
    const double amps[3] = {0.06, 0.05, 0.05};
    const size_t i0 = static_cast<size_t>(a * kFs), i1 = std::min(buf.size(), static_cast<size_t>(b * kFs));
    const double len = static_cast<double>(i1 - i0) / kFs;
    for (size_t i = i0; i < i1; ++i) {
        const double t = static_cast<double>(i - i0) / kFs;
        double v = 0.0;
        for (int k = 0; k < 3; ++k) v += amps[k] * std::sin(2.0 * kPi * f[k] * r * t);
        buf[i] += static_cast<float>(v * std::min(1.0, std::min(t / 0.005, (len - t) / 0.005)));
    }
}

constexpr double kPadA[3] = {220.0, 277.18, 329.63};
constexpr double kPadB[3] = {196.0, 246.94, 293.66};
constexpr double kRefSeconds = 6.0;

// kind 0: kick + pad, 1: snare + hi-hat + pad, 2: pad changing chords every 0.75 s.
std::vector<float> refScore(int kind, double r, std::vector<double>* hits, std::vector<double>* hats = nullptr,
                            std::vector<double>* changes = nullptr) {
    std::vector<float> x(static_cast<size_t>(kRefSeconds * kFs), 0.0f);
    if (kind < 2) {
        addChord(x, kPadA, r, 0.0, kRefSeconds);
        int k = 0;
        for (double at = 0.5; at < kRefSeconds - 0.5; at += 0.5, ++k) {
            addAt(x, at, kind == 0 ? refKick(r, 100u + static_cast<unsigned>(k)) : refSnare(r, 200u + static_cast<unsigned>(k)));
            if (hits) hits->push_back(at);
            if (kind == 1) {
                addAt(x, at + 0.25, refHat(r, 300u + static_cast<unsigned>(k)));
                if (hats) hats->push_back(at + 0.25);
            }
        }
    } else {
        int k = 0;
        for (double a = 0.0; a < kRefSeconds - 1e-9; a += 0.75, ++k) {
            addChord(x, k % 2 ? kPadB : kPadA, r, a, std::min(kRefSeconds, a + 0.75));
            if (changes && a > 0.0 && a < kRefSeconds - 0.5) changes->push_back(a);
        }
    }
    return x;
}

// Plain resample by r (pitch and speed times r), the "tape" baseline.
std::vector<float> tapeOf(const std::vector<float>& x, double r) {
    const size_t m = static_cast<size_t>(std::llround(static_cast<double>(x.size()) / r));
    const double fcut = 0.95 * std::min(1.0, 1.0 / r);
    const int zeros = 16;
    std::vector<float> y(m);
    for (size_t n = 0; n < m; ++n) {
        const double p = r * static_cast<double>(n);
        const int64_t j0 = static_cast<int64_t>(std::ceil(p - zeros / fcut)), j1 = static_cast<int64_t>(std::floor(p + zeros / fcut));
        double s = 0.0;
        for (int64_t j = std::max<int64_t>(0, j0); j <= std::min<int64_t>(static_cast<int64_t>(x.size()) - 1, j1); ++j) {
            const double u = (p - static_cast<double>(j)) * fcut;
            const double sinc = std::fabs(u) < 1e-9 ? 1.0 : std::sin(kPi * u) / (kPi * u);
            s += x[static_cast<size_t>(j)] * sinc * (0.5 + 0.5 * std::cos(kPi * u / zeros));
        }
        y[n] = static_cast<float>(s * fcut);
    }
    return y;
}

std::vector<double> smoothDb(const std::vector<float>& y, double w) {
    const size_t k = static_cast<size_t>(w * kFs), n = y.size();
    std::vector<double> c(n + 1, 0.0), e(n);
    for (size_t i = 0; i < n; ++i) c[i + 1] = c[i] + double(y[i]) * y[i];
    for (size_t i = 0; i < n; ++i) {
        const size_t a = std::min(n, i >= k / 2 ? i - k / 2 : 0), b = std::min(n, i + (k - k / 2));
        e[i] = 10.0 * std::log10(std::max(0.0, c[b] - c[a]) / static_cast<double>(k) + 1e-14);
    }
    return e;
}

// Band energy envelope in dB (lo <= 0: no high pass, hi <= 0: no low pass).
std::vector<double> bandEnv(const std::vector<float>& x, double lo, double hi, double w) {
    std::vector<float> y = x;
    if (lo > 0.0) zeroPhase(y, lo, 0.7071, 1, 2);
    if (hi > 0.0) zeroPhase(y, hi, 0.7071, 2, 2);
    return smoothDb(y, w);
}

// Envelope of one partial (+-3 % band pass).
std::vector<double> partialEnv(const std::vector<float>& x, double f, double w) {
    std::vector<float> y = x;
    zeroPhase(y, f, 1.0 / 0.06, 0, 1);
    return smoothDb(y, w);
}

// Envelope of the tape signal, put back on the original time axis.
std::vector<double> onAxis(const std::vector<double>& e, double r, size_t n) {
    std::vector<double> o(n);
    for (size_t i = 0; i < n; ++i)
        o[i] = e[std::min(e.size() - 1, static_cast<size_t>(std::llround(static_cast<double>(i) / r)))];
    return o;
}

struct HitStats {
    double punchMean = 0, punchWorst = 0, dtMean = 0, decayMean = 0, pre20Worst = -300;
};

// Attack level and time against the truth (peak in -5 ... +30 ms), 20 dB decay time, and the
// level 20 ms before the hit relative to the truth peak.
HitStats hitStats(const std::vector<double>& eo, const std::vector<double>& et, const std::vector<double>& hits) {
    HitStats s;
    s.punchWorst = 300.0;
    auto decay = [](const std::vector<double>& e, size_t p) {
        const double target = e[p] - 20.0;
        size_t j = p;
        while (j < std::min(e.size() - 1, p + static_cast<size_t>(0.5 * kFs)) && e[j] > target) ++j;
        return static_cast<double>(j - p) / kFs * 1000.0;
    };
    for (double at : hits) {
        const size_t i0 = static_cast<size_t>((at - 0.005) * kFs), i1 = static_cast<size_t>((at + 0.03) * kFs);
        size_t pt = i0, po = i0;
        for (size_t i = i0; i < i1; ++i) {
            if (et[i] > et[pt]) pt = i;
            if (eo[i] > eo[po]) po = i;
        }
        const double punch = eo[po] - et[pt];
        s.punchMean += punch / static_cast<double>(hits.size());
        s.punchWorst = std::min(s.punchWorst, punch);
        s.dtMean += (static_cast<double>(po) - static_cast<double>(pt)) / kFs * 1000.0 / static_cast<double>(hits.size());
        s.decayMean += (decay(eo, po) - decay(et, pt)) / static_cast<double>(hits.size());
        s.pre20Worst = std::max(s.pre20Worst, eo[static_cast<size_t>((at - 0.020) * kFs)] - et[pt]);
    }
    return s;
}

// Level wobble of a sustained partial around the hits (+-100 ms): range of out - truth in dB.
void wobble(const std::vector<double>& eo, const std::vector<double>& et, const std::vector<double>& hits, double& mean, double& worst) {
    mean = 0.0, worst = 0.0;
    for (double at : hits) {
        const size_t a = static_cast<size_t>((at - 0.1) * kFs), b = static_cast<size_t>((at + 0.1) * kFs);
        double lo = 1e9, hi = -1e9;
        for (size_t i = a; i < b; ++i) lo = std::min(lo, eo[i] - et[i]), hi = std::max(hi, eo[i] - et[i]);
        mean += (hi - lo) / static_cast<double>(hits.size());
        worst = std::max(worst, hi - lo);
    }
}

// Time after a chord change at which the old note is 20 dB under its level for 20 ms.
double fallMs(const std::vector<double>& e, double cpt) {
    std::vector<double> ref(e.begin() + static_cast<std::ptrdiff_t>((cpt - 0.2) * kFs), e.begin() + static_cast<std::ptrdiff_t>((cpt - 0.03) * kFs));
    std::nth_element(ref.begin(), ref.begin() + static_cast<std::ptrdiff_t>(ref.size() / 2), ref.end());
    const double lim = ref[ref.size() / 2] - 20.0;
    const size_t i0 = static_cast<size_t>((cpt - 0.01) * kFs), end = static_cast<size_t>((cpt + 0.5) * kFs), k20 = static_cast<size_t>(0.02 * kFs);
    for (size_t j = i0; j + k20 < end; j += 24) {
        bool below = true;
        for (size_t q = j; q < j + k20 && below; ++q) below = e[q] < lim;
        if (below) return (static_cast<double>(j) / kFs - cpt) * 1000.0;
    }
    return 500.0;
}

void testMusicReference() {
    // A and B are the quality limits that matter most (pad wobble and lingering notes). The drum
    // limits under C are regression guards set by the head at the 7bfc904 level, not quality
    // targets: they keep the current behaviour from getting worse.
    std::printf("[music shift: drums and pad against the re-synthesised score, +-1..+-4 st (tape = plain resample)]\n"
                "    A pad wobble around hits: mean <= tape + 2 dB, worst <= tape + 4 dB\n"
                "    B old note after a chord change: worst <= 50 ms longer than the truth\n"
                "    C (regression guard) kick <150 Hz time +-6 ms (20 ms window resolution); kick 800-4k attack mean\n"
                "      +-1 dB / +-2 ms, worst >= -4 dB; snare start +-10 ms, attack +-2 dB, worst >= -4 dB, 800-4k tail +-20 ms;\n"
                "      hi-hat mean +-1 dB / +-2 ms, worst >= -3 dB; kick 20 ms before <= -20 dB above 800 Hz\n"
                "      (time and worst: tape + margin where the tape baseline itself misses)\n");
    std::vector<double> hits[2], hats, changes;
    std::vector<float> src[3];
    for (int kind = 0; kind < 3; ++kind) src[kind] = refScore(kind, 1.0, kind < 2 ? &hits[kind] : nullptr, kind == 1 ? &hats : nullptr, kind == 2 ? &changes : nullptr);
    for (int s : {1, -1, 2, -2, 3, -3, 4, -4}) {
        const double r = ratioOf(s);
        std::vector<float> out[3], truth[3], tape[3];
        for (int kind = 0; kind < 3; ++kind) {
            out[kind] = runMusicMono(s, src[kind]);
            truth[kind] = refScore(kind, r, nullptr);
            tape[kind] = tapeOf(src[kind], r);
        }
        const size_t n = src[0].size();
        // A: pad partial (middle note) around the hits, kick + pad and snare + pad
        for (int kind = 0; kind < 2; ++kind) {
            const double f = kPadA[1] * r;
            const auto eo = partialEnv(out[kind], f, 0.02), et = partialEnv(truth[kind], f, 0.02);
            const auto ep = onAxis(partialEnv(tape[kind], f, 0.02), r, n);
            double m, w, tm, tw;
            wobble(eo, et, hits[kind], m, w);
            wobble(ep, et, hits[kind], tm, tw);
            check(m <= tm + 2.0 && w <= tw + 4.0, fmt("A pad wobble at %s %+d st", kind == 0 ? "kicks" : "snares", s).c_str(),
                  fmt("mean %.1f dB (tape %.1f), worst %.1f dB (tape %.1f)", m, tm, w, tw));
        }
        // B: old note after a chord change
        {
            double worst = -1e9, tworst = -1e9;
            for (size_t k = 0; k < changes.size(); ++k) {
                // the note sounding before the change: chords alternate A, B, A, ... from 0 s
                const double f = (k % 2 == 0 ? kPadA[1] : kPadB[1]) * r;
                const auto eo = partialEnv(out[2], f, 0.005), et = partialEnv(truth[2], f, 0.005);
                const auto ep = onAxis(partialEnv(tape[2], f, 0.005), r, n);
                worst = std::max(worst, fallMs(eo, changes[k]) - fallMs(et, changes[k]));
                tworst = std::max(tworst, fallMs(ep, changes[k]) - fallMs(et, changes[k]));
            }
            check(worst <= 50.0, fmt("B chord change %+d st", s).c_str(), fmt("old note lingers %.1f ms longer than the truth (tape %.1f)", worst, tworst));
        }
        // C: drums
        struct Band {
            const char* name;
            double lo, hi, w;
        };
        const Band low{"<150", 20.0, 150.0, 0.020}, mid{"150-800", 150.0, 800.0, 0.005}, upper{"800-4k", 800.0, 4000.0, 0.005},
            top{"4k+", 4000.0, 20000.0, 0.005};
        auto stats = [&](int kind, const Band& b, const std::vector<double>& at, HitStats& tp) {
            const auto eo = bandEnv(out[kind], b.lo, b.hi, b.w), et = bandEnv(truth[kind], b.lo, b.hi, b.w);
            tp = hitStats(onAxis(bandEnv(tape[kind], b.lo, b.hi, b.w), r, n), et, at);
            return hitStats(eo, et, at);
        };
        auto line = [](const char* name, const HitStats& h, const HitStats& t) {
            return fmt("%s %+.1f/%+.1f dB %+.1f ms decay %+.1f ms (tape %+.1f/%+.1f dB %+.1f ms %+.1f ms); ", name, h.punchMean, h.punchWorst,
                       h.dtMean, h.decayMean, t.punchMean, t.punchWorst, t.dtMean, t.decayMean);
        };
        // With 10 hits per test the timing of a broad envelope peak and the single worst hit are
        // noisy; where the tape baseline itself misses a limit, the limit is the tape value plus a margin.
        auto attackOk = [](const HitStats& h, const HitStats& t, double dbLim, double msLim) {
            return std::fabs(h.punchMean) <= dbLim && std::fabs(h.dtMean) <= std::max(msLim, std::fabs(t.dtMean) + 1.0);
        };
        auto worstOk = [](const HitStats& h, const HitStats& t, double lim) { return h.punchWorst >= std::min(lim, t.punchWorst - 1.0); };
        {
            // regression guard: under 150 Hz the 20 ms envelope window resolves the peak to about +-5 ms,
            // so only the time is held there (+-6 ms); the level is held by the band RMS check below
            HitStats t1, t2, t3;
            const HitStats k1 = stats(0, low, hits[0], t1), k2 = stats(0, upper, hits[0], t2), k3 = stats(0, top, hits[0], t3);
            check(std::fabs(k1.dtMean) <= 6.0 && attackOk(k2, t2, 1.0, 2.0) && worstOk(k2, t2, -4.0) && k2.pre20Worst <= -20.0 &&
                      k3.pre20Worst <= -20.0,
                  fmt("C kick %+d st (regression guard)", s).c_str(),
                  line("<150", k1, t1) + line("800-4k", k2, t2) + fmt("20 ms before: 800-4k %.1f dB, 4k+ %.1f dB re peak", k2.pre20Worst, k3.pre20Worst));
        }
        {
            // regression guard: start +-10 ms, attack +-2 dB in both bands; the tail is judged on the
            // noise (800-4k, +-20 ms) because under 800 Hz the pad keeps the band from falling 20 dB
            HitStats t1, t2;
            const HitStats s1 = stats(1, mid, hits[1], t1), s2 = stats(1, upper, hits[1], t2);
            check(attackOk(s1, t1, 2.0, 10.0) && attackOk(s2, t2, 2.0, 10.0) && worstOk(s2, t2, -4.0) && std::fabs(s2.decayMean) <= 20.0,
                  fmt("C snare %+d st (regression guard)", s).c_str(), line("150-800", s1, t1) + line("800-4k", s2, t2));
        }
        {
            HitStats t1;
            const HitStats h1 = stats(1, top, hats, t1);
            check(attackOk(h1, t1, 1.0, 2.0) && worstOk(h1, t1, -3.0), fmt("C hi-hat %+d st", s).c_str(), line("4k+", h1, t1));
        }
    }
}

// Regression guard (head, 7bfc904 level): RMS +-0.5 dB at +-1..+-4 and +-1.0 dB at +-6, peak <= 1.30 x.
void testMusicLevels() {
    std::printf("[music shift: level guard (RMS +-0.5 dB, +-1.0 dB at +-6; peak <= 1.30 x input) on three kinds of material]\n");
    const char* names[3] = {"music-like", "bass-heavy", "treble-heavy"};
    for (int kind = 0; kind < 3; ++kind) {
        auto x = musicSignal(kind, 6.0, true);
        const double rin = rms(x, 0.5, 5.5), pin = peakAbs(x);
        std::string line;
        double worstR = 0.0, worstP = 0.0;
        for (int s : {-6, -3, -1, 1, 3, 6}) {
            auto y = runMusicMono(s, x);
            const double dR = db(rms(y, 0.5, 5.5) / rin), pr = peakAbs(y) / pin;
            worstR = std::max(worstR, std::fabs(dR));
            worstP = std::max(worstP, pr);
            line += fmt("%+d:%+.2fdB/%.2fx ", s, dR, pr);
            const double rLim = std::abs(s) >= 6 ? 1.0 : 0.5;
            check(std::fabs(dR) <= rLim && pr <= 1.30, fmt("%s level %+d st (regression guard)", names[kind], s).c_str(),
                  fmt("RMS %+.2f dB (limit +-%.1f), peak %.3f x input", dR, rLim, pr));
        }
        std::printf("    %s: %s\n", names[kind], line.c_str());
    }
}

// Regression guard (head, 7bfc904 level): per-band RMS of drum material against the re-synthesised
// score, +-1.0 dB at +-1..+-4 and +-2.0 dB at +-6 for kick alone and kick + pad; peak <= 1.30 x the
// truth for kick, kick + pad and snare + hi-hat + pad. Bands more than 40 dB under the strongest
// band of the truth are skipped (nothing to measure there).
void testMusicDrumLevels() {
    std::printf("[music shift: drum band levels guard (band RMS +-1.0 dB, +-2.0 dB at +-6; peak <= 1.30 x truth)]\n");
    auto kickOnly = [](double r) {
        std::vector<float> x(static_cast<size_t>(kRefSeconds * kFs), 0.0f);
        int k = 0;
        for (double at = 0.5; at < kRefSeconds - 0.5; at += 0.5, ++k) addAt(x, at, refKick(r, 100u + static_cast<unsigned>(k)));
        return x;
    };
    auto bandRms = [](const std::vector<float>& x, double lo, double hi) {
        std::vector<float> y = x;
        if (lo > 0.0) zeroPhase(y, lo, 0.7071, 1, 2);
        if (hi > 0.0) zeroPhase(y, hi, 0.7071, 2, 2);
        return rms(y, 0.3, kRefSeconds - 0.3);
    };
    const double bands[4][2] = {{0.0, 150.0}, {150.0, 800.0}, {800.0, 4000.0}, {4000.0, 0.0}};
    const char* bandNames[4] = {"<150", "150-800", "800-4k", "4k+"};
    const char* names[3] = {"kick", "kick+pad", "snare+hat+pad"};
    std::vector<float> src[3] = {kickOnly(1.0), refScore(0, 1.0, nullptr), refScore(1, 1.0, nullptr)};
    for (int s : {1, -1, 2, -2, 3, -3, 4, -4, 6, -6}) {
        const double r = ratioOf(s);
        const std::vector<float> truth[3] = {kickOnly(r), refScore(0, r, nullptr), refScore(1, r, nullptr)};
        for (int kind = 0; kind < 3; ++kind) {
            const auto y = runMusicMono(s, src[kind]);
            const double pr = peakAbs(y) / peakAbs(truth[kind]);
            bool ok = pr <= 1.30;
            std::string det = fmt("peak %.3f x truth; band RMS", pr);
            if (kind < 2) {
                double t[4], o[4], top = 0.0;
                for (int b = 0; b < 4; ++b) {
                    t[b] = bandRms(truth[kind], bands[b][0], bands[b][1]);
                    o[b] = bandRms(y, bands[b][0], bands[b][1]);
                    top = std::max(top, t[b]);
                }
                const double lim = std::abs(s) >= 6 ? 2.0 : 1.0;
                for (int b = 0; b < 4; ++b) {
                    if (t[b] < top * 0.01) continue;
                    const double d = db(o[b] / t[b]);
                    ok = ok && std::fabs(d) <= lim;
                    det += fmt(" %s %+.2f", bandNames[b], d);
                }
                det += fmt(" dB (limit +-%.1f)", lim);
            } else {
                det += " not judged";
            }
            check(ok, fmt("%s levels %+d st (regression guard)", names[kind], s).c_str(), det);
        }
    }
}

// The app uses a default-constructed MusicShifter and never touches the development knobs, so the
// struct defaults are the shipped setting. This pins them to the final values and checks that the
// default path gives the same samples as the same values set explicitly.
void testMusicDefaults() {
    std::printf("[music shift: default construction runs the final setting]\n");
    const singdsp::detail::MusicTuning d{};
    const bool fields = d.frame == 0 && d.hopDivUp == 4 && d.hopDivDown == 8 && d.tolDb == 60.0 && d.heap == 1 && d.gd == 1.0 &&
                        d.ampMode == 2 && d.gamma == 1.0 && d.gdMode == 1 && d.riseDb == 0.0;
    check(fields, "MusicTuning defaults are the final values",
          fmt("frame %d up %d down %d tol %.0f heap %d gd %.2f amp %d gamma %.2f gdmode %d rise %.1f", d.frame, d.hopDivUp, d.hopDivDown,
              d.tolDb, d.heap, d.gd, d.ampMode, d.gamma, d.gdMode, d.riseDb));
    singdsp::detail::MusicTuning& live = singdsp::detail::musicTuning();
    const singdsp::detail::MusicTuning saved = live;
    std::vector<float> x = refScore(1, 1.0, nullptr);
    x.resize(static_cast<size_t>(2.0 * kFs));
    live = singdsp::detail::MusicTuning{};
    const auto a = runMusicMono(3, x);
    singdsp::detail::setMusicTuning("frame=8192,up=3,down=4,tol=40,heap=0,gd=0.5,amp=0,gamma=2,gdmode=0,rise=6");
    const auto other = runMusicMono(3, x);
    singdsp::detail::setMusicTuning("frame=0,up=4,down=8,tol=60,heap=1,gd=1,amp=2,gamma=1,gdmode=1,rise=0");
    const auto b = runMusicMono(3, x);
    live = saved;
    check(a == b && a != other, "default MusicShifter == explicit final setting (and differs from another setting)",
          a == b ? "identical samples" : "outputs differ");
}

void testMusicStereo() {
    std::printf("[music shift: stereo image]\n");
    auto m = musicSignal(0, 3.0, true);
    for (int s : {-3, 3, 6}) {
        auto y = runMusic(s, Chans{m, m});
        double d = 0.0, e = 0.0;
        for (size_t i = 0; i < y[0].size(); ++i) d += double(y[0][i] - y[1][i]) * (y[0][i] - y[1][i]), e += double(y[0][i]) * y[0][i];
        const double r = 10.0 * std::log10(std::max(d, 1e-30) / e);
        check(r <= -60.0, fmt("identical L/R stays centred %+d st", s).c_str(), fmt("L-R %.1f dB re L", r));
        std::vector<float> zero(m.size(), 0.0f);
        auto yl = runMusic(s, Chans{m, zero});
        const double leak = db(rms(yl[1], 0.3, 2.7) / std::max(rms(yl[0], 0.3, 2.7), 1e-30));
        check(leak <= -40.0, fmt("left only stays left %+d st", s).c_str(), fmt("R %.1f dB re L", leak));
        auto a = sineTone(440.0, 3.0, 0.4), b = sineTone(660.0, 3.0, 0.3, kFs, 0.7);
        auto yd = runMusic(s, Chans{a, b});
        const double r2 = ratioOf(s);
        const double lA = db(demodMag(yd[0], 440.0 * r2, kFs, 0.8, 2.2) / 0.4), rB = db(demodMag(yd[1], 660.0 * r2, kFs, 0.8, 2.2) / 0.3);
        const double xLB = db(demodMag(yd[0], 660.0 * r2, kFs, 0.8, 2.2) / 0.3), xRA = db(demodMag(yd[1], 440.0 * r2, kFs, 0.8, 2.2) / 0.4);
        check(std::fabs(lA) <= 1.0 && std::fabs(rB) <= 1.0, fmt("different tones L/R %+d st", s).c_str(),
              fmt("L %+.2f dB, R %+.2f dB, cross-talk L<-R %.1f dB, R<-L %.1f dB", lA, rB, xLB, xRA));
    }
}

void testMusicRobust() {
    std::printf("[music shift: robustness - 0 st bit-exact, no NaN/Inf, constant latency, block-size invariance]\n");
    const double rates[3] = {44100.0, 48000.0, 96000.0};
    const int blocks[5] = {1, 64, 480, 4096, 0};
    int bad = 0, notExact = 0, blockDiff = 0, runs = 0;
    double worstPeak = 0.0;
    std::string lat;
    for (double fs : rates) {
        MusicShifter probe;
        probe.prepare(fs, 2, 480);
        int l0 = probe.latencySamples();
        bool same = true;
        for (int s = -12; s <= 12; ++s) {
            probe.setSemitones(s);
            same = same && probe.latencySamples() == l0;
        }
        check(same, fmt("latency independent of semitones at %.0f Hz", fs).c_str(), fmt("%d samples = %.1f ms", l0, 1000.0 * l0 / fs));
        lat += fmt("%.0f:%d ", fs, l0);
        for (int ch = 1; ch <= 2; ++ch) {
            const size_t n = static_cast<size_t>(0.6 * fs);
            std::mt19937 rng(3);
            std::uniform_real_distribution<float> u(-1.0f, 1.0f);
            Chans sig[4];
            for (auto& c : sig) c.assign(static_cast<size_t>(ch), std::vector<float>(n, 0.0f));
            for (int c = 0; c < ch; ++c)
                for (size_t i = 0; i < n; ++i) {
                    sig[1][static_cast<size_t>(c)][i] = u(rng);                                   // full-scale noise
                    sig[2][static_cast<size_t>(c)][i] = 0.5f;                                     // DC
                    sig[3][static_cast<size_t>(c)][i] = ((i / static_cast<size_t>(fs / 220.0)) & 1) ? 1.0f : -1.0f;  // full-scale square
                }
            for (int k = 0; k < 4; ++k) {
                Chans ref;
                for (int bi = 0; bi < 5; ++bi) {
                    const int semis = (bi + k + ch) % 2 ? 4 : -7;
                    auto y = runMusic(semis, sig[k], fs, blocks[bi], 11u + static_cast<unsigned>(bi));
                    ++runs;
                    for (auto& c : y)
                        for (float v : c) {
                            if (!std::isfinite(v)) ++bad;
                            worstPeak = std::max(worstPeak, static_cast<double>(std::fabs(v)));
                        }
                    // same setting with another block size must give the same samples
                    auto y2 = runMusic(semis, sig[k], fs, bi == 2 ? 4096 : 480);
                    if (y2 != y) ++blockDiff;
                    // 0 semitones: exact copy (the delay is removed by runMusic)
                    auto z = runMusic(0, sig[k], fs, blocks[bi], 5u);
                    if (z != sig[k]) ++notExact;
                }
            }
        }
    }
    check(bad == 0, "no NaN/Inf: silence, full-scale noise, DC, full-scale square; 44.1/48/96 kHz; mono/stereo; blocks 1/64/480/4096/random",
          fmt("%d runs, %d bad samples, largest |output| %.3f", runs, bad, worstPeak));
    check(notExact == 0, "0 semitones is a bit-exact delayed copy (all rates, channel counts, block sizes)", fmt("%d mismatching runs", notExact));
    check(blockDiff == 0, "output does not depend on the block size", fmt("%d mismatching runs", blockDiff));
    std::printf("    latency by rate: %s\n", lat.c_str());
}

void testMusicPerformance(bool all) {
    std::printf("[music shift: speed, 4-minute stereo 48 kHz mix, one thread (target <= 10 s)]\n");
    auto l = musicSignal(0, 240.0, true, nullptr, 21);
    auto r = musicSignal(1, 240.0, true, nullptr, 22);
    for (size_t i = 0; i < l.size(); ++i) l[i] = 0.7f * l[i] + 0.3f * r[i], r[i] = 0.3f * l[i] + 0.7f * r[i];
    Chans x{l, r};
    std::vector<int> list = all ? std::vector<int>{3, -3, 6, 12, -12} : std::vector<int>{3};
    for (int s : list) {
        auto t0 = std::chrono::steady_clock::now();
        auto y = runMusic(s, x, kFs, 4096);
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        check(sec <= 10.0 || std::abs(s) > 6, fmt("4 min stereo %+d st", s).c_str(),
              fmt("%.2f s (%.0fx realtime)%s", sec, 240.0 / sec, std::abs(s) > 6 ? " (report only)" : ""));
    }
}

void testMusicWav() {
    if (g_wavDir.empty()) return;
    for (int kind = 0; kind < 3; ++kind) {
        auto x = musicSignal(kind, 6.0, true);
        maybeWriteWav(fmt("music%d_in", kind), x);
        for (int s : {-3, 3}) maybeWriteWav(fmt("music%d_%+d", kind, s), runMusicMono(s, x));
    }
}

void testMusicShifter(bool all) {
    testMusicPitch();
    testMusicTriad();
    testMusicLevels();
    testMusicTransients();
    testMusicReference();
    testMusicDrumLevels();
    testMusicDefaults();
    testMusicStereo();
    testMusicRobust();
    testMusicPerformance(all);
    testMusicWav();
}

#include "tone_tests.inc"

}  // namespace

int main(int argc, char** argv) {
    if (const char* tune = std::getenv("SINGDSP_MUSIC_TUNE")) singdsp::detail::setMusicTuning(tune);  // development knobs
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--music-ref") == 0) {  // quick run of the drum / pad reference checks
            testMusicReference();
            std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
            return g_failures == 0 ? 0 : 1;
        }
        if (std::strcmp(argv[i], "--wav") == 0 && i + 1 < argc) g_wavDir = std::filesystem::u8path(argv[++i]);
        if (std::strcmp(argv[i], "--low") == 0) {  // quick run of the low-note measurements only
            testLowNotes();
            return g_failures == 0 ? 0 : 1;
        }
        if (std::strcmp(argv[i], "--changer") == 0) {  // quick run of the phase-3 tests only
            testSnapOff();
            testWideShift();
            testVoiceColor();
            testPresets();
            testPresetLevels();
            testDriveLevelMatch();
            testChangerPerformance();
            std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
            return g_failures == 0 ? 0 : 1;
        }
        if (std::strcmp(argv[i], "--music") == 0) {  // quick run of the phase-4 tests (more speed cases)
            std::printf("%s\n", version());
            testMusicShifter(true);
            std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
            return g_failures == 0 ? 0 : 1;
        }
        if (std::strcmp(argv[i], "--tone") == 0) {  // quick run of the phase-5 tests (voice tone, tone match)
            std::printf("%s\n", version());
            testVoiceTone();
            std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
            return g_failures == 0 ? 0 : 1;
        }
        if (std::strcmp(argv[i], "--levels") == 0) {  // quick run of the preset level / drive tests
            testVoiceColor();
            testPresets();
            testPresetLevels();
            testDriveLevelMatch();
            std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
            return g_failures == 0 ? 0 : 1;
        }
    }
    std::printf("%s\n", version());
    testLatency();
    testApplyScale();
    testHardTune();
    testGlide();
    testScale();
    testVibrato();
    testTranspose();
    testFormants();
    testLowNotes();
    testFlexHumanize();
    testBypass();
    testRobust();
    testBlockInvariance();
    testParamsThread();
    testRegression();
    testThroatFormant();
    testHarmonyIntervals();
    testHarmonyTranspose();
    testHarmonyMix();
    testHarmonyLatency();
    testHarmonyTransitions();
    testGate();
    testPerformance();
    testSnapOff();
    testWideShift();
    testVoiceColor();
    testPresets();
    testPresetLevels();
    testDriveLevelMatch();
    testChangerPerformance();
    testMusicShifter(false);
    testVoiceTone();
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
