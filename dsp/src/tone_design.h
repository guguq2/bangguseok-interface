// tone_design.h - coefficient design for VoiceTone (internal; also used by the tests).
//
// Every band is one biquad (a0 = 1). Reference responses are the RBJ Audio EQ Cookbook analog
// prototypes (s normalised to the band frequency):
//   bell        H(s) = (s^2 + s A/Q + 1) / (s^2 + s/(A Q) + 1)                 A = 10^(dB/40)
//   low shelf   H(s) = A (s^2 + s sqrt(A)/Q + A) / (A s^2 + s sqrt(A)/Q + 1)
//   high shelf  H(s) = A (A s^2 + s sqrt(A)/Q + 1) / (s^2 + s sqrt(A)/Q + A)
//   high-pass   H(s) = s^2 / (s^2 + s/Q + 1)
// The plain Cookbook digital filters come from the bilinear transform, which squeezes the whole
// analog axis into 0 ... fs/2: a 10 kHz bell or a 12 kHz shelf at 48 kHz comes out narrower /
// lower than its analog prototype ("cramping", up to ~6 dB here). Decramping used here
// (after Vicanek, "Matched Second Order Digital Filters", 2016): the poles are mapped with the
// matched z-transform (z = e^(sT), exact pole frequency and damping), and the numerator is
// chosen in Vicanek's phi basis |H|^2 = (B0 phi0 + B1 phi1 + B2 phi2) / (A0 phi0 + A1 phi1 +
// A2 phi2), phi0 = cos^2(w/2), phi1 = sin^2(w/2), phi2 = 4 phi0 phi1. Vicanek fixes B0..B2 by
// matching three frequencies; here they are the least-squares fit (relative error of |H|^2) on
// 20 log-spaced frequencies 20 Hz ... min(20 kHz, 0.49 fs) plus 0.5/0.8/1/1.25/2 x the band
// frequency, which halves the worst error near Nyquist against the three-point match. Both the
// Cookbook and the matched design are evaluated on that grid and the closer one is kept (the
// Cookbook one wins for low bands, where it is already exact and the fit has nothing to add).
// A single second-order section cannot follow the analog curve exactly up to fs/2; the measured
// worst error is in the tests (tone table).
#pragma once

#include "singdsp/singdsp.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace singdsp {
namespace tone {

constexpr double kPi = 3.14159265358979323846;

struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    std::complex<double> at(double hz, double fs) const {
        const std::complex<double> z1 = std::polar(1.0, -2.0 * kPi * hz / fs);
        const std::complex<double> z2 = z1 * z1;
        return (b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2);
    }
    double mag2(double hz, double fs) const { return std::norm(at(hz, fs)); }
};

inline double dbToA(double gainDb) { return std::pow(10.0, gainDb / 40.0); }

// analog prototype at w = f / f0
inline std::complex<double> analog(ToneBandKind k, double A, double Q, double w) {
    const std::complex<double> s(0.0, w);
    const std::complex<double> s2 = s * s;
    const double sA = std::sqrt(A);
    switch (k) {
        case ToneBandKind::Bell: return (s2 + s * (A / Q) + 1.0) / (s2 + s / (A * Q) + 1.0);
        case ToneBandKind::LowShelf: return A * (s2 + s * (sA / Q) + A) / (A * s2 + s * (sA / Q) + 1.0);
        case ToneBandKind::HighShelf: return A * (A * s2 + s * (sA / Q) + 1.0) / (s2 + s * (sA / Q) + A);
        case ToneBandKind::LowCut: return s2 / (s2 + s / Q + 1.0);
    }
    return 1.0;
}

// RBJ Cookbook (bilinear, f0 pre-warped)
inline Biquad cookbook(ToneBandKind k, double f0, double gainDb, double Q, double fs) {
    const double A = dbToA(gainDb), w0 = 2.0 * kPi * f0 / fs, c = std::cos(w0), al = std::sin(w0) / (2.0 * Q);
    const double sA = std::sqrt(A);
    double b0, b1, b2, a0, a1, a2;
    switch (k) {
        case ToneBandKind::Bell:
            b0 = 1.0 + al * A; b1 = -2.0 * c; b2 = 1.0 - al * A;
            a0 = 1.0 + al / A; a1 = -2.0 * c; a2 = 1.0 - al / A;
            break;
        case ToneBandKind::LowShelf:
            b0 = A * ((A + 1) - (A - 1) * c + 2 * sA * al); b1 = 2 * A * ((A - 1) - (A + 1) * c);
            b2 = A * ((A + 1) - (A - 1) * c - 2 * sA * al);
            a0 = (A + 1) + (A - 1) * c + 2 * sA * al; a1 = -2 * ((A - 1) + (A + 1) * c);
            a2 = (A + 1) + (A - 1) * c - 2 * sA * al;
            break;
        case ToneBandKind::HighShelf:
            b0 = A * ((A + 1) + (A - 1) * c + 2 * sA * al); b1 = -2 * A * ((A - 1) + (A + 1) * c);
            b2 = A * ((A + 1) + (A - 1) * c - 2 * sA * al);
            a0 = (A + 1) - (A - 1) * c + 2 * sA * al; a1 = 2 * ((A - 1) - (A + 1) * c);
            a2 = (A + 1) - (A - 1) * c - 2 * sA * al;
            break;
        default:  // high-pass
            b0 = (1.0 + c) * 0.5; b1 = -(1.0 + c); b2 = (1.0 + c) * 0.5;
            a0 = 1.0 + al; a1 = -2.0 * c; a2 = 1.0 - al;
            break;
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// matched-z poles + least-squares numerator (see the file comment); ok = false when the fit
// cannot be factored (then the Cookbook filter is used)
inline Biquad matchedFit(ToneBandKind k, double f0, double gainDb, double Q, double fs, const double* grid, int n,
                         bool& ok) {
    const double A = dbToA(gainDb), w0 = 2.0 * kPi * f0 / fs;
    double wp = 1.0, zeta = 0.5 / Q;
    if (k == ToneBandKind::Bell) zeta = 0.5 / (A * Q);
    else if (k == ToneBandKind::LowShelf) wp = 1.0 / std::sqrt(A);
    else if (k == ToneBandKind::HighShelf) wp = std::sqrt(A);
    const double w = wp * w0;
    double a1;
    if (zeta <= 1.0) a1 = -2.0 * std::exp(-zeta * w) * std::cos(std::sqrt(1.0 - zeta * zeta) * w);
    else a1 = -2.0 * std::exp(-zeta * w) * std::cosh(std::sqrt(zeta * zeta - 1.0) * w);
    const double a2 = std::exp(-2.0 * zeta * w);
    const double A0 = (1 + a1 + a2) * (1 + a1 + a2), A1 = (1 - a1 + a2) * (1 - a1 + a2), A2 = -4.0 * a2;
    // normal equations of min sum ((B . phi) / T - 1)^2
    double m[3][3] = {}, v[3] = {};
    for (int i = 0; i < n; ++i) {
        const double wi = 2.0 * kPi * grid[i] / fs;
        const double p0 = std::cos(wi * 0.5) * std::cos(wi * 0.5), p1 = std::sin(wi * 0.5) * std::sin(wi * 0.5);
        const double ph[3] = {p0, p1, 4.0 * p0 * p1};
        const double T = std::norm(analog(k, A, Q, grid[i] / f0)) * (A0 * ph[0] + A1 * ph[1] + A2 * ph[2]);
        if (!(T > 1e-300)) continue;
        for (int r = 0; r < 3; ++r) {
            v[r] += ph[r] / T;
            for (int c = 0; c < 3; ++c) m[r][c] += ph[r] * ph[c] / (T * T);
        }
    }
    // 3x3 solve (Cramer)
    auto det3 = [](double a[3][3]) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
               a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double d = det3(m);
    ok = std::isfinite(d) && std::abs(d) > 0.0;
    if (!ok) return {};
    double B[3];
    for (int c = 0; c < 3; ++c) {
        double t[3][3];
        for (int r = 0; r < 3; ++r)
            for (int q = 0; q < 3; ++q) t[r][q] = q == c ? v[r] : m[r][q];
        B[c] = det3(t) / d;
    }
    if (!(B[0] >= 0.0) || !(B[1] >= 0.0)) { ok = false; return {}; }
    const double sB0 = std::sqrt(B[0]), sB1 = std::sqrt(B[1]);
    const double W = 0.5 * (sB0 + sB1);
    const double b0 = 0.5 * (W + std::sqrt(std::max(0.0, W * W + B[2])));
    if (!(b0 > 0.0)) { ok = false; return {}; }
    Biquad q{b0, 0.5 * (sB0 - sB1), -B[2] / (4.0 * b0), a1, a2};
    ok = std::isfinite(q.b0) && std::isfinite(q.b1) && std::isfinite(q.b2);
    return q;
}

// the filter VoiceTone runs for one shelf / bell
inline Biquad design(ToneBandKind k, double f0, double gainDb, double Q, double fs) {
    f0 = std::clamp(f0, 10.0, 0.49 * fs);
    const Biquad cb = cookbook(k, f0, gainDb, Q, fs);
    if (k == ToneBandKind::LowCut || f0 < fs / 480.0) return cb;   // <= 100 Hz at 48 kHz: the Cookbook filter is exact
    double grid[25];
    int n = 0;
    const double top = std::min(20000.0, 0.49 * fs);
    for (int i = 0; i < 20; ++i) grid[n++] = 20.0 * std::pow(top / 20.0, i / 19.0);
    for (double mult : {0.5, 0.8, 1.0, 1.25, 2.0})
        if (f0 * mult >= 20.0 && f0 * mult <= top) grid[n++] = f0 * mult;
    bool ok = false;
    const Biquad mf = matchedFit(k, f0, gainDb, Q, fs, grid, n, ok);
    if (!ok) return cb;
    const double A = dbToA(gainDb);
    double eCb = 0.0, eMf = 0.0;
    for (int i = 0; i < n; ++i) {
        const double ref = 10.0 * std::log10(std::norm(analog(k, A, Q, grid[i] / f0)));
        eCb = std::max(eCb, std::abs(10.0 * std::log10(cb.mag2(grid[i], fs)) - ref));
        const double em = std::abs(10.0 * std::log10(mf.mag2(grid[i], fs)) - ref);
        eMf = std::max(eMf, std::isfinite(em) ? em : 1e9);
    }
    return eMf < eCb ? mf : cb;
}

// Long-term average speech spectrum, 1/3-octave band levels in dB (relative; only the shape is
// used), 63 Hz ... 16 kHz: the combined male + female "universal" LTASS of Byrne et al. (1994),
// "An international comparison of long-term average speech spectra", JASA 96(4) 2108-2120,
// as the table is commonly reproduced (normal vocal effort, 70 dB SPL overall). Check against
// the paper's table before relying on single values.
inline const double* ltassTable() {
    static const double t[25] = {38.6, 43.5, 54.4, 57.7, 56.8, 60.2, 60.3, 59.0, 62.1, 62.1, 60.5, 56.8, 53.7,
                                 53.0, 52.0, 48.7, 48.1, 46.8, 45.6, 44.5, 44.3, 43.7, 43.4, 41.3, 40.7};
    return t;   // index i <-> 63 Hz * 2^(i/3)
}
// LTASS level at hz (interpolated in log frequency, held flat outside 63 Hz ... 16 kHz)
inline double ltassDb(double hz) {
    const double x = 3.0 * std::log2(std::max(hz, 1.0) / 63.0);
    if (x <= 0.0) return ltassTable()[0];
    if (x >= 24.0) return ltassTable()[24];
    const int i = (int) x;
    const double f = x - i;
    return ltassTable()[i] * (1.0 - f) + ltassTable()[i + 1] * f;
}

// ITU-R BS.1770-4 K-weighting at 48 kHz (pre-filter shelf + RLB high-pass), as power gain at hz
inline double kWeight2(double hz) {
    static const Biquad pre{1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585};
    static const Biquad rlb{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};
    const double h = std::min(hz, 23900.0);
    return pre.mag2(h, 48000.0) * rlb.mag2(h, 48000.0);
}

}  // namespace tone
}  // namespace singdsp
