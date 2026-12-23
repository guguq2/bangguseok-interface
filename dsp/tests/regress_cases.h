// Regression cases for the phase-1 PitchCorrector output. Uses only the phase-1 API so the same file
// can be compiled against commit ae06b9a to record reference hashes (FNV-1a over the float bits).
#pragma once

#include "singdsp/singdsp.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace regress {

inline std::vector<float> voiceLike(double seconds, double fs, double f0, double vibCents, double glideCents,
                                    double noise, unsigned seed) {
    const size_t n = static_cast<size_t>(seconds * fs);
    std::vector<float> out(n);
    double ph = 0.0, prev = 0.0, y1 = 0.0, y2 = 0.0, z1 = 0.0, z2 = 0.0;
    unsigned s = seed;
    const double pi = 3.14159265358979323846;
    const double r1 = std::exp(-pi * 90.0 / fs), r2 = std::exp(-pi * 110.0 / fs);
    const double a11 = -2.0 * r1 * std::cos(2.0 * pi * 650.0 / fs), a12 = r1 * r1;
    const double a21 = -2.0 * r2 * std::cos(2.0 * pi * 1500.0 / fs), a22 = r2 * r2;
    for (size_t i = 0; i < n; ++i) {
        const double t = i / fs;
        const double cents = glideCents * t / seconds + vibCents * std::sin(2.0 * pi * 5.3 * t);
        const double f = f0 * std::pow(2.0, cents / 1200.0);
        double g = ph < 0.4 ? 0.5 * (1.0 - std::cos(pi * ph / 0.4)) : ph < 0.56 ? std::cos(pi * (ph - 0.4) / 0.32) : 0.0;
        double src = g - prev;
        prev = g;
        double y = (1.0 - r1) * src - a11 * y1 - a12 * y2;
        y2 = y1, y1 = y;
        double z = (1.0 - r2) * src - a21 * z1 - a22 * z2;
        z2 = z1, z1 = z;
        s = s * 1664525u + 1013904223u;
        const double rnd = (static_cast<double>(s >> 8) / 16777216.0) * 2.0 - 1.0;
        out[i] = static_cast<float>(8.0 * y + 5.0 * z + noise * rnd);
        ph += f / fs;
        ph -= std::floor(ph);
    }
    return out;
}

inline uint64_t fnv(const std::vector<float>& v) {
    uint64_t h = 1469598103934665603ull;
    for (float f : v) {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        for (int k = 0; k < 4; ++k) {
            h ^= (u >> (8 * k)) & 0xffu;
            h *= 1099511628211ull;
        }
    }
    return h;
}

struct Case {
    const char* name;
    double f0, vib, glide, noise;
    int transpose;
    singdsp::VoiceType voice;
    singdsp::Scale scale;
    float retune, humanize, flex, nv;
};

constexpr int kCases = 6;
inline Case caseAt(int i) {
    using singdsp::Scale;
    using singdsp::VoiceType;
    const Case c[kCases] = {
        {"pulse 220 glide+vib, C major, retune 20", 220.0, 30.0, 250.0, 0.002, 2, VoiceType::AltoTenor, Scale::Major, 20.f, 30.f, 20.f, -5.f},
        {"pulse 233 hard tune chromatic", 233.0, 0.0, 0.0, 0.0, 0, VoiceType::AltoTenor, Scale::Chromatic, 0.f, 0.f, 0.f, 0.f},
        {"pulse 112 LowMale +12", 112.0, 20.0, 0.0, 0.001, 12, VoiceType::LowMale, Scale::Chromatic, 0.f, 0.f, 0.f, 0.f},
        {"pulse 450 Soprano -12, breathy", 450.0, 40.0, -150.0, 0.02, -12, VoiceType::Soprano, Scale::Minor, 60.f, 50.f, 0.f, 8.f},
        {"pulse 330 +7 slow retune", 330.0, 25.0, 100.0, 0.005, 7, VoiceType::AltoTenor, Scale::Major, 200.f, 0.f, 40.f, 0.f},
        {"pulse 75 LowMale (below 108 Hz) hard tune", 75.0, 15.0, 80.0, 0.002, 0, VoiceType::LowMale, Scale::Chromatic, 0.f, 0.f, 0.f, 0.f},
    };
    return c[i];
}

inline std::vector<float> render(int i, double fs = 48000.0, int block = 480) {
    const Case c = caseAt(i);
    std::vector<float> x = voiceLike(2.0, fs, c.f0, c.vib, c.glide, c.noise, 1234u + static_cast<unsigned>(i));
    singdsp::TuneParams p;
    p.key = 2;
    p.scale = c.scale;
    singdsp::applyScale(p);
    p.transpose = c.transpose;
    p.voice = c.voice;
    p.retuneSpeed = c.retune;
    p.humanize = c.humanize;
    p.flexTune = c.flex;
    p.naturalVibrato = c.nv;
    singdsp::PitchCorrector pc;
    pc.prepare(fs, block);
    pc.setParams(p);
    for (size_t pos = 0; pos < x.size(); pos += static_cast<size_t>(block)) {
        const size_t nb = x.size() - pos < static_cast<size_t>(block) ? x.size() - pos : static_cast<size_t>(block);
        pc.process(x.data() + pos, static_cast<int>(nb));
    }
    return x;
}

}  // namespace regress
