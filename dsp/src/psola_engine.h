// Shared real-time PSOLA engine used by PitchCorrector and Harmonizer.
//
//   Analyzer   : input ring, FIR decimation, YIN every hop, voicing state, analysis pitch marks.
//   SynthVoice : one TD-PSOLA output voice (synthesis marks, grain overlap-add, delay L output).
//
// Everything is driven sample by sample from the Analyzer's global sample counter, so results do
// not depend on how the host splits the stream into blocks. See pitch_corrector.cpp for the overview.
#pragma once

#include "singdsp/singdsp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace singdsp {
namespace detail {

constexpr double kPi = 3.14159265358979323846;

template <class T>
inline T clampv(T v, T lo, T hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline size_t nextPow2(size_t v) {
    size_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

struct VoiceRange {
    double fmin, fmax;
};

inline VoiceRange rangeFor(VoiceType v) {
    switch (v) {
        case VoiceType::Soprano: return {150.0, 1400.0};
        case VoiceType::LowMale: return {55.0, 500.0};
        case VoiceType::Instrument: return {50.0, 1600.0};
        case VoiceType::AltoTenor:
        default: return {85.0, 900.0};
    }
}

// =====================================================================================================
class Analyzer {
public:
    // configuration
    double fs = 48000.0;
    int L = 0;      // output delay (latencySamples)
    int Hmax = 0;   // largest grain half-width that fits the latency
    int Dlook = 0;  // how far behind the input a synthesis mark is built
    int D = 1;      // decimation factor for the detector
    int hopD = 1;   // detector hop in decimated samples
    int Tuv = 1;    // mark spacing while unvoiced

    // buffers
    std::vector<float> in;
    int64_t mask = 0;
    std::vector<float> dec;
    int64_t decMask = 0;
    std::vector<double> fir, win, diff, cmnd;
    int64_t n = 0;   // index of the sample being processed
    int64_t nd = 0;  // decimated samples written so far

    // detector configuration
    VoiceType voiceCfg = VoiceType::AltoTenor;
    int W = 0, tauMin = 2, tauMax = 2;
    double fmin = 85.0, fmax = 900.0;
    double tracking = 50.0;

    // voicing state
    bool voiced = false;
    int holdHops = 0;
    double f0 = 0.0, T0 = 0.0;

    // analysis marks (fractional positions)
    static constexpr int kMarks = 64;
    double marks[kMarks] = {};
    int markHead = 0, markCount = 0;
    double lastMark = 0.0;
    bool lastMarkVoiced = false;

    void prepare(double sampleRate, VoiceType voice) {
        fs = sampleRate > 4000.0 ? sampleRate : 48000.0;
        D = std::max(1, static_cast<int>(std::lround(fs / 12000.0)));
        const double fsd = fs / D;
        L = static_cast<int>(std::floor(0.020 * fs));
        Hmax = static_cast<int>(std::floor(0.0092 * fs));
        Dlook = L - Hmax - 2;
        Tuv = std::max(8, static_cast<int>(std::lround(0.005 * fs)));
        hopD = std::max(1, static_cast<int>(std::lround(fs / 375.0 / D)));

        in.assign(ringSize(), 0.0f);
        mask = static_cast<int64_t>(in.size()) - 1;

        // Detector buffers sized for the widest voice range so voice changes never allocate.
        const int tauMaxAll = static_cast<int>(std::ceil(fsd / 50.0)) + 2;
        const size_t dring = nextPow2(static_cast<size_t>(4 * tauMaxAll + 64));
        dec.assign(dring, 0.0f);
        decMask = static_cast<int64_t>(dring) - 1;
        win.assign(static_cast<size_t>(2 * tauMaxAll + 8), 0.0);
        diff.assign(static_cast<size_t>(tauMaxAll + 8), 0.0);
        cmnd.assign(static_cast<size_t>(tauMaxAll + 8), 0.0);

        // Anti-alias FIR for decimation: Blackman-windowed sinc, cutoff 0.42/D cycles per input sample
        // (84% of the decimated Nyquist), 8*D+1 taps.
        if (D > 1) {
            const int taps = 8 * D + 1, M = taps / 2;
            const double fc = 0.42 / D;
            fir.assign(static_cast<size_t>(taps), 0.0);
            double sum = 0.0;
            for (int k = 0; k < taps; ++k) {
                const double t = k - M;
                const double sinc = t == 0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * t) / (kPi * t);
                const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * k / (taps - 1)) + 0.08 * std::cos(4.0 * kPi * k / (taps - 1));
                fir[static_cast<size_t>(k)] = sinc * w;
                sum += sinc * w;
            }
            for (double& c : fir) c /= sum;
        } else {
            fir.assign(1, 1.0);
        }
        configureVoice(voice);
    }

    size_t ringSize() const { return nextPow2(std::max<size_t>(4096, static_cast<size_t>(0.25 * fs))); }

    void configureVoice(VoiceType v) {
        voiceCfg = v;
        const VoiceRange r = rangeFor(v);
        fmin = r.fmin;
        fmax = r.fmax;
        const double fsd = fs / D;
        tauMin = std::max(2, static_cast<int>(std::floor(fsd / fmax)));
        tauMax = static_cast<int>(std::ceil(fsd / fmin)) + 1;
        W = tauMax;
    }

    void reset() {
        std::fill(in.begin(), in.end(), 0.0f);
        std::fill(dec.begin(), dec.end(), 0.0f);
        n = nd = 0;
        voiced = false;
        holdHops = 0;
        f0 = T0 = 0.0;
        markHead = 0;
        markCount = 1;
        marks[0] = 0.0;
        lastMark = 0.0;
        lastMarkVoiced = false;
    }

    inline float x(int64_t i) const { return in[static_cast<size_t>(i & mask)]; }

    // Writes one input sample and runs decimation; returns true when a detector hop happened
    // (vNow / fNow then hold the raw detection result).
    bool push(float xin, bool& vNow, double& fNow) {
        if (!std::isfinite(xin)) xin = 0.0f;
        in[static_cast<size_t>(n & mask)] = xin;
        if (n % D != 0) return false;
        const int taps = static_cast<int>(fir.size());
        double v = 0.0;
        for (int k = 0; k < taps; ++k) v += fir[static_cast<size_t>(k)] * x(n - k);
        dec[static_cast<size_t>(nd & decMask)] = static_cast<float>(v);
        ++nd;
        if (nd % hopD != 0) return false;
        fNow = 0.0;
        vNow = detect(fNow);
        return true;
    }

    // Applies a detection result to the voicing state (short dropouts are held). Returns the
    // previous voiced flag.
    bool updateVoicing(bool vNow, double fNow) {
        const bool was = voiced;
        if (vNow) {
            voiced = true;
            f0 = fNow;
            holdHops = 0;
        } else if (voiced && ++holdHops <= 2) {
            // short dropout: keep the last pitch
        } else {
            voiced = false;
        }
        if (voiced) T0 = fs / f0;
        return was;
    }

    double hopSeconds() const { return static_cast<double>(hopD) * D / fs; }

    // ---------------------------------------------------------------- YIN
    bool detect(double& fOut) {
        const int span = W + tauMax;
        if (nd < span + 1) return false;
        const int64_t base = nd - span;
        double energy = 0.0;
        for (int i = 0; i < span; ++i) {
            const double v = dec[static_cast<size_t>((base + i) & decMask)];
            win[static_cast<size_t>(i)] = v;
            energy += v * v;
        }
        if (energy / span < 1e-6) return false;  // below about -60 dBFS RMS

        const double* w = win.data();
        double running = 0.0;
        cmnd[0] = 1.0;
        for (int tau = 1; tau <= tauMax; ++tau) {
            double s = 0.0;
            const double* a = w;
            const double* b = w + tau;
            for (int j = 0; j < W; ++j) {
                const double d = a[j] - b[j];
                s += d * d;
            }
            diff[static_cast<size_t>(tau)] = s;
            running += s;
            cmnd[static_cast<size_t>(tau)] = running > 0.0 ? s * tau / running : 1.0;
        }
        const double trk = clampv(tracking, 0.0, 100.0);
        double thr = 0.25 - 0.19 * trk / 100.0;       // relaxed 0.25 ... choosy 0.06
        if (voiced) thr = std::min(0.35, thr * 1.5);  // easier to stay voiced than to become voiced
        int found = -1;
        for (int tau = tauMin; tau < tauMax; ++tau) {
            if (cmnd[static_cast<size_t>(tau)] < thr) {
                while (tau + 1 < tauMax && cmnd[static_cast<size_t>(tau + 1)] < cmnd[static_cast<size_t>(tau)]) ++tau;
                found = tau;
                break;
            }
        }
        if (found < 0) return false;

        // Octave guard: when the first dip is not clean (a strong 2nd/3rd harmonic, e.g. sitting on a
        // formant, makes the half period look periodic), prefer a multiple of it whose dip is much
        // deeper. A real period has a near-zero dip and is never replaced.
        const double c0 = cmnd[static_cast<size_t>(found)];
        if (c0 > 0.05) {
            int bestTau = found;
            double bestC = c0;
            for (int k = 2; k <= 3; ++k) {
                const int lo = found * k - k, hi = found * k + k;
                if (hi >= tauMax) break;
                for (int t = lo; t <= hi; ++t) {
                    const double c = cmnd[static_cast<size_t>(t)];
                    if (c < 0.5 * c0 && c < bestC && c <= cmnd[static_cast<size_t>(t - 1)] && c <= cmnd[static_cast<size_t>(t + 1)]) {
                        bestC = c;
                        bestTau = t;
                    }
                }
            }
            found = bestTau;
        }

        // Refine on the full-rate signal around found * D with a parabola through the minimum.
        const int tc = found * D;
        const int lo = std::max(2, tc - D), hi = tc + D;
        const int Wf = W * D;
        const int64_t b0 = n - static_cast<int64_t>(Wf + hi + 1);
        double tauBest = static_cast<double>(tc);
        if (b0 >= 0) {
            double dv[64];
            const int cnt = hi - lo + 3;  // lags lo-1 .. hi+1
            if (cnt <= 64) {
                for (int k = 0; k < cnt; ++k) {
                    const int tau = lo - 1 + k;
                    double s = 0.0;
                    for (int j = 0; j < Wf; ++j) {
                        const double d = static_cast<double>(x(b0 + j)) - x(b0 + j + tau);
                        s += d * d;
                    }
                    dv[k] = s;
                }
                int kb = 1;
                for (int k = 2; k <= cnt - 2; ++k)
                    if (dv[k] < dv[kb]) kb = k;
                const double ym = dv[kb - 1], y0 = dv[kb], yp = dv[kb + 1];
                const double den = ym - 2.0 * y0 + yp;
                const double off = den > 1e-20 ? clampv(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
                tauBest = (lo - 1 + kb) + off;
            }
        }
        const double f = fs / tauBest;
        if (!(f >= fmin * 0.9 && f <= fmax * 1.1)) return false;
        fOut = f;
        return true;
    }

    // ---------------------------------------------------------------- analysis marks
    void pushMark(double pos, bool v) {
        markHead = (markHead + 1) % kMarks;
        marks[markHead] = pos;
        markCount = std::min(markCount + 1, kMarks);
        lastMark = pos;
        lastMarkVoiced = v;
    }

    void placeMarks() {
        for (int guard = 0; guard < 8; ++guard) {
            if (!voiced) {
                const double cand = lastMark + Tuv;
                if (cand > static_cast<double>(n)) return;
                pushMark(cand, false);
                continue;
            }
            const int Ti = std::max(8, static_cast<int>(std::lround(T0)));
            if (!lastMarkVoiced) {
                // Voicing onset: put the first mark on the energy peak of the next period.
                const int m = std::max(1, Ti / 8);
                const int64_t lo = static_cast<int64_t>(std::ceil(lastMark)) + std::max(1, Tuv / 2);
                const int64_t hi = lo + Ti - 1;
                if (hi + m > n) return;
                double e = 0.0;
                for (int64_t k = lo - m; k <= lo + m; ++k) e += static_cast<double>(x(k)) * x(k);
                double be = e;
                int64_t best = lo;
                for (int64_t i = lo + 1; i <= hi; ++i) {
                    const double add = x(i + m), sub = x(i - m - 1);
                    e += add * add - sub * sub;
                    if (e > be) {
                        be = e;
                        best = i;
                    }
                }
                pushMark(static_cast<double>(best), true);
                continue;
            }
            // Next period: best normalised match with the waveform around the previous mark within
            // +-10% of T0, parabola-refined, fractional part carried (no drift).
            const int r = std::max(1, static_cast<int>(std::lround(0.1 * Ti)));
            const int hc = std::max(4, std::min(Ti / 2, 256));
            const int64_t R = static_cast<int64_t>(std::llround(lastMark));
            const int64_t cand = R + Ti;
            if (cand + r + 1 + hc > n) return;
            double sc[2 * 64 + 3];
            const int rr = std::min(r, 64);
            for (int q = -rr - 1; q <= rr + 1; ++q) {
                const int64_t i = cand + q;
                double num = 0.0, den = 0.0;
                for (int k = -hc; k <= hc; ++k) {
                    const double b = x(i + k);
                    num += static_cast<double>(x(R + k)) * b;
                    den += b * b;
                }
                sc[q + rr + 1] = num / std::sqrt(den + 1e-12);
            }
            int qb = 1;
            for (int q = 2; q <= 2 * rr + 1; ++q)
                if (sc[q] > sc[qb]) qb = q;
            const double ym = sc[qb - 1], y0 = sc[qb], yp = sc[qb + 1];
            const double den = ym - 2.0 * y0 + yp;
            const double off = den < -1e-12 ? clampv(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
            const double peak = static_cast<double>(cand + (qb - rr - 1)) + off;
            pushMark(lastMark + (peak - static_cast<double>(R)), true);
        }
    }
};

// =====================================================================================================
// One PSOLA output voice. ratio = output/input pitch; rho = grain read rate (spectral-envelope scale):
// rho == 1 keeps formants, rho == ratio moves them with the pitch, 1/throat lengthens the vocal tract.
class SynthVoice {
public:
    std::vector<float> acc, wsum;
    double sNext = 0.0;

    void prepare(size_t ring) {
        acc.assign(ring, 0.0f);
        wsum.assign(ring, 0.0f);
    }
    void reset(const Analyzer& a) {
        std::fill(acc.begin(), acc.end(), 0.0f);
        std::fill(wsum.begin(), wsum.end(), 0.0f);
        sNext = a.Hmax + 2.0;
    }

    // followMarks (voice changer, snap = false): the voiced synthesis spacing is the measured spacing
    // of the analysis marks at the synthesis point instead of the detector period, so the output pitch
    // follows the input period by period (no lag behind fast speech glides, and with ratio 1 the
    // synthesis marks stay a constant offset from the analysis marks: no period repeated or skipped).
    void run(const Analyzer& a, double ratio, double rho, bool followMarks = false) {
        while (sNext + a.Dlook <= static_cast<double>(a.n)) synthOne(a, ratio, rho, followMarks);
    }

    // Returns the corrected sample for output index n - L (0 before the first L samples).
    double emit(const Analyzer& a) {
        const int64_t o = a.n - a.L;
        if (o < 0) return 0.0;
        const size_t oi = static_cast<size_t>(o & a.mask);
        const double ws = wsum[oi];
        const double norm = ws >= 1.0 ? std::sqrt(ws) : std::max(ws, 0.25);
        const double wet = acc[oi] / norm;
        acc[oi] = 0.0f;
        wsum[oi] = 0.0f;
        return wet;
    }

private:
    // Nearest analysis mark whose input span [a - reach, a + reach] is already in the buffer.
    static double pickMark(const Analyzer& a, double s, double reach) {
        double best = -1.0;
        double bd = 1e300;
        for (int k = 0; k < a.markCount; ++k) {
            const double m = a.marks[(a.markHead - k + Analyzer::kMarks) % Analyzer::kMarks];
            if (m + reach > static_cast<double>(a.n) || m - reach < 0.0) continue;
            const double d = std::abs(m - s);
            if (d < bd) {
                bd = d;
                best = m;
            } else if (m < s) {
                break;  // marks only get older from here
            }
        }
        return best;
    }

    // Input period at time t from the analysis-mark spacings: each spacing is the period at the
    // middle of its two marks; interpolate between the two spacings around t, or extrapolate the
    // trend of the newest two when t is past them (the next mark is often not placed yet for low
    // voices), limited to +-10 %. 0 if no plausible spacing (unvoiced marks, onsets).
    static double localPeriod(const Analyzer& a, double t) {
        auto mk = [&](int k) { return a.marks[(a.markHead - k + Analyzer::kMarks) % Analyzer::kMarks]; };
        auto plausible = [&](double d) { return d >= 0.6 * a.T0 && d <= 1.6 * a.T0; };
        double P[6], C[6];
        int np = 0;
        for (int k = 0; k + 1 < a.markCount && np < 6; ++k) {
            const double d = mk(k) - mk(k + 1);
            if (!plausible(d)) break;
            P[np] = d;
            C[np] = 0.5 * (mk(k) + mk(k + 1));
            ++np;
            if (C[np - 1] < t - 2.0 * a.T0) break;  // far enough back
        }
        if (np == 0) return 0.0;
        if (np == 1 || t >= C[0]) {
            if (np == 1) return P[0];
            const double slope = (P[0] - P[1]) / (C[0] - C[1]);
            return clampv(P[0] + slope * (t - C[0]), 0.9 * P[0], 1.1 * P[0]);
        }
        for (int i = 0; i + 1 < np; ++i)
            if (t <= C[i] && t >= C[i + 1]) return P[i + 1] + (P[i] - P[i + 1]) * (t - C[i + 1]) / (C[i] - C[i + 1]);
        return P[np - 1];
    }

    void synthOne(const Analyzer& a, double ratio, double rho, bool followMarks) {
        const double s = sNext;
        double Ta = a.voiced ? a.T0 : static_cast<double>(a.Tuv);
        if (followMarks && a.voiced) {
            // period in the middle of the output period that starts at s
            const double loc = localPeriod(a, s + 0.5 * a.T0 / ratio);
            if (loc > 0.0) Ta = loc;
        }
        const double Ts = clampv(Ta / ratio, 8.0, 2.0 * a.Hmax);
        if (rho == 1.0) {
            // Phase-1 path (bit-exact): voiced grains of two analysis periods (keeps the envelope);
            // unvoiced grains wide enough to always overlap.
            const double h = clampv(a.voiced ? Ta : std::max(Ta, Ts), 4.0, static_cast<double>(a.Hmax));
            const double best = pickMark(a, s, std::ceil(h) + 2.0);
            if (best >= 0.0) {
                const int64_t j0 = static_cast<int64_t>(std::floor(s - h)) + 1;
                const int64_t j1 = static_cast<int64_t>(std::ceil(s + h)) - 1;
                const double p0 = best + (static_cast<double>(j0) - s);
                const int64_t ib = static_cast<int64_t>(std::floor(p0));
                const double t = p0 - static_cast<double>(ib);
                const double t2 = t * t, t3 = t2 * t;
                const double c0 = -0.5 * t3 + t2 - 0.5 * t;
                const double c1 = 1.5 * t3 - 2.5 * t2 + 1.0;
                const double c2 = -1.5 * t3 + 2.0 * t2 + 0.5 * t;
                const double c3 = 0.5 * t3 - 0.5 * t2;
                const double k = kPi / h;
                // Low notes (two-period grain does not fit the latency, T0 > Hmax): a Hann grain of
                // half-width Hmax leaves a dip in the window sum between marks that the normaliser has to
                // fill (and cannot below 0.25). Use a flat-top grain whose raised-cosine edges span exactly
                // the overlap with the neighbours (2h - Ts), so the grains sum to ~1 like a period
                // cut-and-splice. Everything that fits (T0 <= Hmax) keeps the Hann grain bit-exactly.
                const bool flat = a.voiced && Ta > static_cast<double>(a.Hmax);
                const double tl = flat ? clampv(2.0 * h - Ts, 16.0, h) : h;
                const double kt = kPi / tl, flatEnd = h - tl;
                for (int64_t j = j0; j <= j1; ++j) {
                    const int64_t idx = ib + (j - j0);
                    const double dj = std::abs(static_cast<double>(j) - s);
                    const double w = !flat ? 0.5 + 0.5 * std::cos((static_cast<double>(j) - s) * k)
                                           : dj <= flatEnd ? 1.0 : 0.5 + 0.5 * std::cos((dj - flatEnd) * kt);
                    const double v = c0 * a.x(idx - 1) + c1 * a.x(idx) + c2 * a.x(idx + 1) + c3 * a.x(idx + 2);
                    const size_t o = static_cast<size_t>(j & a.mask);
                    acc[o] += static_cast<float>(w * v);
                    wsum[o] += static_cast<float>(w);
                }
            }
        } else {
            // Grain read at rate rho: input span hIn = rho * hOut around the mark, laid out over hOut.
            // Voiced: the input span stays two analysis periods so the grain still holds one glottal
            // cycle; its spectrum is scaled by rho. hOut is capped by the latency budget (Hmax).
            // Unvoiced: half-width Ts, so the Hann grains sum to exactly 1. (Wider grains overlap
            // `ratio` times; the sqrt normaliser is right for noise but a voiced onset read before
            // voicing is detected adds coherently: +26 % at +8 st.)
            const double hOutWanted = a.voiced ? Ta / rho : Ts;
            const double hOut = clampv(hOutWanted, 4.0, static_cast<double>(a.Hmax));
            const double hIn = hOut * rho;
            const double best = pickMark(a, s, std::ceil(hIn) + 3.0);
            if (best >= 0.0) {
                const int64_t j0 = static_cast<int64_t>(std::floor(s - hOut)) + 1;
                const int64_t j1 = static_cast<int64_t>(std::ceil(s + hOut)) - 1;
                const double k = kPi / hOut;
                for (int64_t j = j0; j <= j1; ++j) {
                    const double tt = static_cast<double>(j) - s;
                    const double pos = best + rho * tt;
                    const double fl = std::floor(pos);
                    const int64_t idx = static_cast<int64_t>(fl);
                    const double t = pos - fl;
                    const double t2 = t * t, t3 = t2 * t;
                    const double v = (-0.5 * t3 + t2 - 0.5 * t) * a.x(idx - 1) + (1.5 * t3 - 2.5 * t2 + 1.0) * a.x(idx) +
                                     (-1.5 * t3 + 2.0 * t2 + 0.5 * t) * a.x(idx + 1) + (0.5 * t3 - 0.5 * t2) * a.x(idx + 2);
                    const double w = 0.5 + 0.5 * std::cos(tt * k);
                    const size_t o = static_cast<size_t>(j & a.mask);
                    acc[o] += static_cast<float>(w * v);
                    wsum[o] += static_cast<float>(w);
                }
            }
        }
        sNext = s + Ts;
    }
};

}  // namespace detail
}  // namespace singdsp
