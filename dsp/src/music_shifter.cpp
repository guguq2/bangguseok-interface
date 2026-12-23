// music_shifter.cpp - key change for finished mixes (backing track, recorded harmony), phase 4.
//
// Method: a phase-vocoder time stretch by the pitch ratio r, followed by a windowed-sinc
// resampler that reads the stretched stream r times faster. The length stays the same and
// every frequency moves by r.
//  * Hann frames of about 170 ms (8192 samples at 44.1/48 kHz). The larger of the analysis and
//    synthesis hops is N/4 for up shifts and N/8 for down shifts, so both overlap by >= 75 %.
//  * Phase-gradient heap integration (Prusa & Holighaus, "Phase vocoder done right"): every
//    frame, the bins are visited from the loudest down. A bin that was loud in the previous
//    frame continues its own phase (time integration of its measured frequency); a bin that
//    is new, such as a drum hit over a pad, takes its phase from an already placed louder
//    neighbour (frequency integration of the measured local time). Sustained tones therefore
//    keep their phase through a hit, and hits keep their shape - there is no onset detector
//    and no per-hit switching.
//  * The local time tau of each bin comes from reassignment (the spectrum taken with the
//    time-weighted window (n - N/2) w(n), divided by the plain one). It is exactly zero for a
//    steady tone, so sustained partials get no spurious phase offset between bins.
//  * Frequency integration scales that local time by r, so a hit at local time tau in the
//    analysis frame lands at r * tau in the stretched frame: exactly where the time map sends
//    it. Bins whose phase came from frequency integration are re-weighted by w(r tau) / w(tau)
//    so that the overlap-add of the moved content still sums to one.
//  * The phase work is a per-bin rotation applied to every channel alike, and both phase
//    gradients are measured on the cross spectra of all channels. Inter-channel phase and
//    level differences therefore survive exactly: L = R stays L = R, a hard-left source stays left.
//  * The latency is the same for every semitone setting; 0 semitones is a plain delay line.
//  * The settings in music_tuning.h are development knobs; the defaults are the shipped
//    behaviour and a default-constructed MusicShifter always uses them (pinned by a test).
//
// Known limits (measured against a re-synthesised score, 7bfc904):
//  * Up shifts (+2 and more) shorten snare tails a little: the 800-4k noise tail is up to about
//    15 ms shorter (+2: -11 ms, +3: -14 ms, +4: -7 ms) and starts 3-6 ms late.
//  * Kick peaks can drop on up shifts: up to about 3 dB at +3 / +4 (peak 0.70-0.76 x), because
//    body and click are re-aligned by a few ms; the band energies stay (within about 1 dB).
//  * At +-6 timbre and level errors grow: band RMS up to 1.8 dB (kick at +6), snare tail
//    about 19 ms shorter, kick peak 0.65 x at +6.
#include "singdsp/singdsp.h"

#include "music_tuning.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace singdsp {
namespace detail {

MusicTuning& musicTuning() {
    static MusicTuning t;
    return t;
}

void setMusicTuning(const char* spec) {
    if (spec == nullptr) return;
    MusicTuning& t = musicTuning();
    std::string s(spec);
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find(',', at);
        if (end == std::string::npos) end = s.size();
        const std::string item = s.substr(at, end - at);
        at = end + 1;
        const size_t eq = item.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = item.substr(0, eq);
        const double v = std::atof(item.c_str() + eq + 1);
        if (k == "frame") t.frame = static_cast<int>(v);
        else if (k == "up") t.hopDivUp = std::max(2, static_cast<int>(v));
        else if (k == "down") t.hopDivDown = std::max(2, static_cast<int>(v));
        else if (k == "tol") t.tolDb = std::clamp(v, 10.0, 160.0);
        else if (k == "heap") t.heap = static_cast<int>(v);
        else if (k == "gd") t.gd = v;
        else if (k == "amp") t.ampMode = static_cast<int>(v);
        else if (k == "gamma") t.gamma = v;
        else if (k == "gdmode") t.gdMode = static_cast<int>(v);
        else if (k == "rise") t.riseDb = v;
    }
}

}  // namespace detail

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

inline double wrapPi(double a) { return a - kTwoPi * std::floor((a + kPi) / kTwoPi); }

// Real FFT of size n through a complex radix-2 FFT of size n/2.
class RealFft {
public:
    void init(int n) {
        n_ = n;
        m_ = n / 2;
        int bits = 0;
        while ((1 << bits) < m_) ++bits;
        rev_.assign(static_cast<size_t>(m_), 0);
        for (int i = 0; i < m_; ++i) {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            rev_[static_cast<size_t>(i)] = r;
        }
        const int halfM = std::max(1, m_ / 2);
        cs_.assign(static_cast<size_t>(halfM), 1.0);
        sn_.assign(static_cast<size_t>(halfM), 0.0);
        for (int k = 0; k < halfM; ++k) {
            cs_[static_cast<size_t>(k)] = std::cos(kTwoPi * k / m_);
            sn_[static_cast<size_t>(k)] = std::sin(kTwoPi * k / m_);
        }
        twr_.assign(static_cast<size_t>(m_ + 1), 0.0);
        twi_.assign(static_cast<size_t>(m_ + 1), 0.0);
        for (int k = 0; k <= m_; ++k) {
            twr_[static_cast<size_t>(k)] = std::cos(kTwoPi * k / n_);
            twi_[static_cast<size_t>(k)] = -std::sin(kTwoPi * k / n_);
        }
        zr_.assign(static_cast<size_t>(m_), 0.0);
        zi_.assign(static_cast<size_t>(m_), 0.0);
    }

    // x: n real samples -> re/im: n/2 + 1 bins (unnormalised DFT).
    void forward(const double* x, double* re, double* im) {
        double* zr = zr_.data();
        double* zi = zi_.data();
        for (int i = 0; i < m_; ++i) {
            zr[i] = x[2 * i];
            zi[i] = x[2 * i + 1];
        }
        fft(zr, zi, false);
        for (int k = 0; k <= m_; ++k) {
            const int a = k == m_ ? 0 : k;
            const int b = k == 0 ? 0 : m_ - k;
            const double ar = zr[a], ai = zi[a];
            const double br = zr[b], bi = -zi[b];  // conj(Z[m - k])
            const double er = 0.5 * (ar + br), ei = 0.5 * (ai + bi);
            const double orr = 0.5 * (ai - bi), oi = -0.5 * (ar - br);  // (Z - conj) / 2j
            const double wr = twr_[static_cast<size_t>(k)], wi = twi_[static_cast<size_t>(k)];
            re[k] = er + wr * orr - wi * oi;
            im[k] = ei + wr * oi + wi * orr;
        }
    }

    // re/im: n/2 + 1 bins -> x: n real samples (scaled by 1/n).
    void inverse(const double* re, const double* im, double* x) {
        double* zr = zr_.data();
        double* zi = zi_.data();
        for (int k = 0; k < m_; ++k) {
            const double ar = re[k], ai = im[k];
            const double br = re[m_ - k], bi = -im[m_ - k];  // conj(X[m - k])
            const double er = 0.5 * (ar + br), ei = 0.5 * (ai + bi);
            const double dr = 0.5 * (ar - br), di = 0.5 * (ai - bi);  // W^k * O
            const double wr = twr_[static_cast<size_t>(k)], wi = twi_[static_cast<size_t>(k)];
            const double orr = dr * wr + di * wi, oi = di * wr - dr * wi;  // divide by W^k
            zr[k] = er - oi;
            zi[k] = ei + orr;
        }
        fft(zr, zi, true);
        const double s = 1.0 / m_;
        for (int i = 0; i < m_; ++i) {
            x[2 * i] = zr[i] * s;
            x[2 * i + 1] = zi[i] * s;
        }
    }

private:
    void fft(double* re, double* im, bool inv) const {
        for (int i = 0; i < m_; ++i) {
            const int j = rev_[static_cast<size_t>(i)];
            if (j > i) {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }
        for (int len = 2; len <= m_; len <<= 1) {
            const int half = len >> 1, step = m_ / len;
            for (int k = 0; k < half; ++k) {
                const double wr = cs_[static_cast<size_t>(k * step)];
                const double wi = inv ? sn_[static_cast<size_t>(k * step)] : -sn_[static_cast<size_t>(k * step)];
                for (int i = k; i < m_; i += len) {
                    const int j = i + half;
                    const double tr = re[j] * wr - im[j] * wi, ti = re[j] * wi + im[j] * wr;
                    re[j] = re[i] - tr;
                    im[j] = im[i] - ti;
                    re[i] += tr;
                    im[i] += ti;
                }
            }
        }
    }

    int n_ = 0, m_ = 0;
    std::vector<int> rev_;
    std::vector<double> cs_, sn_, twr_, twi_, zr_, zi_;
};

double besselI0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 60; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

int64_t nextPow2(int64_t v) {
    int64_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

constexpr int kKernelZeros = 24;      // windowed-sinc half width in zero crossings
constexpr int kKernelRes = 256;       // table points per zero crossing
constexpr double kKaiserBeta = 8.0;   // about -80 dB stop band
constexpr double kCutoff = 0.95;      // pass band edge relative to the lower Nyquist
constexpr int kBucketsPerDb = 4;      // loudness resolution of the visiting order

}  // namespace

struct MusicShifter::Impl {
    // configuration
    bool prepared = false;
    double fs = 48000.0;
    int channels = 1;
    int N = 4096;
    int bins = 2049;
    int latency = 0;
    int semis = 0;
    double ratio = 1.0;
    bool bypass = true;
    int hopS = 1024;
    double hopA = 1024.0;
    double olaGain = 1.0;
    double fc = kCutoff;
    double halfWidth = kKernelZeros / kCutoff;  // resampler reach in stretched samples
    detail::MusicTuning tune;
    int numBuckets = 1;

    // buffers (all sized in prepare)
    RealFft fft;
    std::vector<double> win, winT, frame, P, prevP, logP, prevLogP, rot, rotPrev, tInc, fInc, fDir, fCr, fCi, tau, tRe, tIm, amp, yRe, yIm,
        kernel, taps;
    std::vector<unsigned char> done, viaFreq;
    std::vector<int> head, next, seedHead, seedNext;
    std::vector<double> re[2], im[2], prevRe[2], prevIm[2];
    std::vector<float> inRing[2], yRing[2];
    int64_t inMask = 0, yMask = 0;

    // stream state
    int64_t pos = 0;      // absolute index of the next input sample
    int64_t frameM = 0;   // next frame to run
    int64_t prevC = 0;    // analysis centre of the previous frame
    bool havePrev = false;
    int64_t yZeroed = 0;  // stretched positions below this are cleared for overlap-add

    int64_t centre(int64_t m) const { return std::llround(static_cast<double>(m) * hopA); }

    void configure(double sampleRate, int numChannels) {
        tune = detail::musicTuning();
        fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
        channels = numChannels >= 2 ? 2 : 1;
        // about 170 ms: two bass notes a few semitones apart below 100 Hz still get separate peaks
        N = fs < 32000.0 ? 4096 : fs < 64000.0 ? 8192 : fs < 128000.0 ? 16384 : 32768;
        if (tune.frame >= 256 && tune.frame <= 65536 && (tune.frame & (tune.frame - 1)) == 0) N = tune.frame;
        bins = N / 2 + 1;
        fft.init(N);
        win.assign(static_cast<size_t>(N), 0.0);
        for (int i = 0; i < N; ++i) win[static_cast<size_t>(i)] = 0.5 - 0.5 * std::cos(kTwoPi * i / N);
        winT.assign(static_cast<size_t>(N), 0.0);  // time-weighted window for the reassigned local time
        for (int i = 0; i < N; ++i) winT[static_cast<size_t>(i)] = (i - N / 2) * win[static_cast<size_t>(i)];
        frame.assign(static_cast<size_t>(N), 0.0);
        for (std::vector<double>* v :
             {&P, &prevP, &logP, &prevLogP, &rot, &rotPrev, &tInc, &fInc, &fDir, &fCr, &fCi, &tau, &tRe, &tIm, &amp, &yRe, &yIm})
            v->assign(static_cast<size_t>(bins), 0.0);
        done.assign(static_cast<size_t>(bins), 0);
        viaFreq.assign(static_cast<size_t>(bins), 0);
        numBuckets = static_cast<int>(tune.tolDb * kBucketsPerDb) + 1;
        head.assign(static_cast<size_t>(numBuckets), -1);
        seedHead.assign(static_cast<size_t>(numBuckets), -1);
        next.assign(static_cast<size_t>(2 * bins), -1);
        seedNext.assign(static_cast<size_t>(bins), -1);
        for (int c = 0; c < 2; ++c) {
            re[c].assign(static_cast<size_t>(bins), 0.0);
            im[c].assign(static_cast<size_t>(bins), 0.0);
            prevRe[c].assign(static_cast<size_t>(bins), 0.0);
            prevIm[c].assign(static_cast<size_t>(bins), 0.0);
        }
        // Latency: the worst case over every setting, so it never depends on the semitones.
        double need = 0.0;
        for (int s = -12; s <= 12; ++s) {
            if (s == 0) continue;
            const double r = std::pow(2.0, s / 12.0);
            const double w = kKernelZeros / (kCutoff * std::min(1.0, 1.0 / r));
            need = std::max(need, N / 2.0 + (N / 2.0 + w) / r + 4.0);
        }
        latency = static_cast<int>(std::ceil(need)) + 8;
        inMask = nextPow2(static_cast<int64_t>(latency) + 2 * N + 16) - 1;
        yMask = nextPow2(static_cast<int64_t>(8) * N) - 1;
        for (int c = 0; c < 2; ++c) {
            inRing[c].assign(static_cast<size_t>(inMask + 1), 0.0f);
            yRing[c].assign(static_cast<size_t>(yMask + 1), 0.0f);
        }
        // Windowed-sinc table over u = 0 ... kKernelZeros (in zero crossings).
        const int tableLen = kKernelZeros * kKernelRes + 2;
        kernel.assign(static_cast<size_t>(tableLen), 0.0);
        const double i0b = besselI0(kKaiserBeta);
        for (int i = 0; i < tableLen; ++i) {
            const double u = static_cast<double>(i) / kKernelRes;
            if (u >= kKernelZeros) continue;
            const double x = u / kKernelZeros;
            const double sinc = u == 0.0 ? 1.0 : std::sin(kPi * u) / (kPi * u);
            kernel[static_cast<size_t>(i)] = sinc * besselI0(kKaiserBeta * std::sqrt(1.0 - x * x)) / i0b;
        }
        taps.assign(static_cast<size_t>(2.0 * kKernelZeros / (kCutoff * 0.5)) + 8, 0.0);
        prepared = true;
        applySemitones();
    }

    void applySemitones() {
        ratio = std::pow(2.0, semis / 12.0);
        bypass = semis == 0;
        hopS = ratio > 1.0 ? N / tune.hopDivUp : N / tune.hopDivDown;
        hopA = hopS / ratio;
        olaGain = hopS / (0.375 * N);  // sum of the squared periodic Hann at this hop
        fc = kCutoff * std::min(1.0, 1.0 / ratio);
        halfWidth = kKernelZeros / fc;
        resetStream();
    }

    void resetStream() {
        for (int c = 0; c < 2; ++c) {
            std::fill(inRing[c].begin(), inRing[c].end(), 0.0f);
            std::fill(yRing[c].begin(), yRing[c].end(), 0.0f);
            std::fill(prevRe[c].begin(), prevRe[c].end(), 0.0);
            std::fill(prevIm[c].begin(), prevIm[c].end(), 0.0);
        }
        std::fill(prevP.begin(), prevP.end(), 0.0);
        std::fill(prevLogP.begin(), prevLogP.end(), -400.0);
        std::fill(rot.begin(), rot.end(), 0.0);
        std::fill(rotPrev.begin(), rotPrev.end(), 0.0);
        pos = 0;
        // first frame sees only the silence before the stream
        frameM = -static_cast<int64_t>(std::ceil((N / 2.0 + 1.0) / hopA)) - 1;
        prevC = centre(frameM - 1);
        havePrev = false;
        yZeroed = frameM * hopS - N / 2;
    }

    // Hann value at an offset x from the frame centre.
    double hannAt(double x) const { return std::fabs(x) >= N / 2.0 ? 0.0 : 0.5 + 0.5 * std::cos(kTwoPi * x / N); }

    // Visiting order: bucket 0 is the loudest; louder entries are taken first.
    int bucketOf(double lp, double logMax) const {
        const int b = static_cast<int>((logMax - lp) * kBucketsPerDb);
        return std::clamp(b, 0, numBuckets - 1);
    }

    void runFrame() {
        const int64_t m = frameM;
        const int64_t c = centre(m);
        const int h = static_cast<int>(c - prevC);
        const int64_t start = c - N / 2;
        for (int ch = 0; ch < channels; ++ch) {
            const float* ring = inRing[ch].data();
            for (int i = 0; i < N; ++i)
                frame[static_cast<size_t>(i)] = ring[(start + i) & inMask] * win[static_cast<size_t>(i)];
            fft.forward(frame.data(), re[ch].data(), im[ch].data());
        }
        double maxP = 0.0;
        for (int k = 0; k < bins; ++k) {
            double p = 0.0;
            for (int ch = 0; ch < channels; ++ch)
                p += re[ch][static_cast<size_t>(k)] * re[ch][static_cast<size_t>(k)] +
                     im[ch][static_cast<size_t>(k)] * im[ch][static_cast<size_t>(k)];
            P[static_cast<size_t>(k)] = p;
            logP[static_cast<size_t>(k)] = p > 1e-30 ? 10.0 * std::log10(p) : -300.0;
            maxP = std::max(maxP, p);
        }
        const double logMax = maxP > 1e-30 ? 10.0 * std::log10(maxP) : -300.0;
        const double logTol = logMax - tune.tolDb;
        const double stretch = static_cast<double>(hopS) / h;
        const double rScale = 1.0 + tune.gd * (ratio - 1.0);

        // Time direction: the phase advance of each bin since the previous frame (cross spectrum
        // of all channels), unwrapped around the bin frequency; the stretched frame needs the
        // advance times hopS / h.
        for (int k = 0; k < bins; ++k) {
            const size_t u = static_cast<size_t>(k);
            const double expected = kTwoPi * k / N * h;
            double adv = expected;
            if (havePrev) {
                double cr = 0.0, ci = 0.0;
                for (int ch = 0; ch < channels; ++ch) {
                    cr += re[ch][u] * prevRe[ch][u] + im[ch][u] * prevIm[ch][u];
                    ci += im[ch][u] * prevRe[ch][u] - re[ch][u] * prevIm[ch][u];
                }
                if (cr != 0.0 || ci != 0.0) adv = expected + wrapPi(std::atan2(ci, cr) - expected);
            }
            tInc[u] = adv * (stretch - 1.0);
        }
        // Frequency direction: the phase step from bin k to k + 1 (cross spectrum, the alternating
        // sign of the frame-start reference removed) is -2 pi tau / N for content at local time tau.
        // Placing that content at rScale * tau needs the extra step (rScale - 1) times that.
        for (int k = 0; k + 1 < bins; ++k) {
            const size_t u = static_cast<size_t>(k);
            double cr = 0.0, ci = 0.0;
            for (int ch = 0; ch < channels; ++ch) {
                cr += re[ch][u + 1] * re[ch][u] + im[ch][u + 1] * im[ch][u];
                ci += im[ch][u + 1] * re[ch][u] - re[ch][u + 1] * im[ch][u];
            }
            const double d = (cr == 0.0 && ci == 0.0) ? 0.0 : std::atan2(-ci, -cr);  // arg(-cross)
            fDir[u] = d;
            fCr[u] = -cr;
            fCi[u] = -ci;
            fInc[u] = (rScale - 1.0) * d;
        }
        fDir[static_cast<size_t>(bins - 1)] = fCr[static_cast<size_t>(bins - 1)] = fCi[static_cast<size_t>(bins - 1)] = 0.0;
        // Local time of each bin's content (samples from the frame centre).
        if (tune.gdMode == 1) {
            // Reassignment: tau = Re(X_t conj(X)) / |X|^2 with X_t from the time-weighted window. It is
            // exactly 0 for every bin of a steady tone (also the side lobes, where the phase step
            // between bins jumps by pi) and the click position for a click.
            std::fill(tau.begin(), tau.end(), 0.0);
            for (int ch = 0; ch < channels; ++ch) {
                const float* ring = inRing[ch].data();
                for (int i = 0; i < N; ++i)
                    frame[static_cast<size_t>(i)] = ring[(start + i) & inMask] * winT[static_cast<size_t>(i)];
                fft.forward(frame.data(), tRe.data(), tIm.data());
                for (int k = 0; k < bins; ++k) {
                    const size_t u = static_cast<size_t>(k);
                    tau[u] += tRe[u] * re[ch][u] + tIm[u] * im[ch][u];
                }
            }
            for (int k = 0; k < bins; ++k) {
                const size_t u = static_cast<size_t>(k);
                tau[u] = P[u] > maxP * 1e-16 ? std::clamp(tau[u] / P[u], -N / 2.0, N / 2.0) : 0.0;
            }
            for (int k = 0; k + 1 < bins; ++k)
                fInc[static_cast<size_t>(k)] = -kTwoPi / N * (rScale - 1.0) * 0.5 * (tau[static_cast<size_t>(k)] + tau[static_cast<size_t>(k + 1)]);
        } else {
            tau[0] = tau[static_cast<size_t>(bins - 1)] = 0.0;
            for (int k = 1; k + 1 < bins; ++k) {
                const size_t u = static_cast<size_t>(k);
                tau[u] = -std::atan2(fCi[u - 1] + fCi[u], fCr[u - 1] + fCr[u]) * N / kTwoPi;
            }
        }

        std::fill(done.begin(), done.end(), static_cast<unsigned char>(0));
        std::fill(viaFreq.begin(), viaFreq.end(), static_cast<unsigned char>(0));
        auto timeAssign = [&](int k) {
            const size_t u = static_cast<size_t>(k);
            if (tune.riseDb > 0.0 && havePrev && logP[u] - prevLogP[u] > tune.riseDb) {
                // new content (a hit, a new note): start it as a pure time shift that puts its local
                // time tau at rScale * tau, so the waveform of the attack is kept (not only its envelope)
                rot[u] = wrapPi(-kTwoPi * k / N * (rScale - 1.0) * tau[u]);
            } else {
                rot[u] = wrapPi(rotPrev[u] + tInc[u]);
            }
            done[u] = 1;
        };
        if (tune.heap == 0) {
            for (int k = 0; k < bins; ++k) timeAssign(k);
        } else {
            // Heap integration over the bins above the tolerance, loudest first.
            std::fill(head.begin(), head.end(), -1);
            std::fill(seedHead.begin(), seedHead.end(), -1);
            int top = numBuckets, seedTop = numBuckets, remaining = 0;
            auto push = [&](int id, int b) {
                next[static_cast<size_t>(id)] = head[static_cast<size_t>(b)];
                head[static_cast<size_t>(b)] = id;
                top = std::min(top, b);
            };
            for (int k = 1; k < bins - 1; ++k) {
                const size_t u = static_cast<size_t>(k);
                if (logP[u] < logTol) continue;
                ++remaining;
                const int b = bucketOf(logP[u], logMax);
                seedNext[u] = seedHead[static_cast<size_t>(b)];
                seedHead[static_cast<size_t>(b)] = k;
                seedTop = std::min(seedTop, b);
                if (havePrev && prevLogP[u] >= logTol) push(k, bucketOf(prevLogP[u], logMax));  // previous frame, bin k
            }
            while (remaining > 0) {
                while (top < numBuckets && head[static_cast<size_t>(top)] < 0) ++top;
                if (top >= numBuckets) {
                    // nothing placed to start from (after silence, or an isolated new component):
                    // the loudest unplaced bin continues its own phase
                    int k = -1;
                    while (seedTop < numBuckets && k < 0) {
                        const int s = seedHead[static_cast<size_t>(seedTop)];
                        if (s < 0) {
                            ++seedTop;
                            continue;
                        }
                        seedHead[static_cast<size_t>(seedTop)] = seedNext[static_cast<size_t>(s)];
                        if (done[static_cast<size_t>(s)] == 0) k = s;
                    }
                    if (k < 0) break;
                    timeAssign(k);
                    --remaining;
                    push(bins + k, bucketOf(logP[static_cast<size_t>(k)], logMax));
                    continue;
                }
                const int id = head[static_cast<size_t>(top)];
                head[static_cast<size_t>(top)] = next[static_cast<size_t>(id)];
                if (id < bins) {
                    // previous-frame bin: carry its phase into the same bin of this frame
                    const size_t u = static_cast<size_t>(id);
                    if (done[u] == 0 && logP[u] >= logTol) {
                        timeAssign(id);
                        --remaining;
                        push(bins + id, bucketOf(logP[u], logMax));
                    }
                } else {
                    // placed bin of this frame: hand its phase to the unplaced neighbours
                    const int k = id - bins;
                    for (int nb = k - 1; nb <= k + 1; nb += 2) {
                        if (nb < 1 || nb > bins - 2) continue;
                        const size_t v = static_cast<size_t>(nb);
                        if (done[v] != 0 || logP[v] < logTol) continue;
                        rot[v] = wrapPi(nb > k ? rot[static_cast<size_t>(k)] + fInc[static_cast<size_t>(k)]
                                               : rot[static_cast<size_t>(k)] - fInc[v]);
                        done[v] = 1;
                        viaFreq[v] = 1;
                        --remaining;
                        push(bins + nb, bucketOf(logP[v], logMax));
                    }
                }
            }
            for (int k = 0; k < bins; ++k)
                if (done[static_cast<size_t>(k)] == 0) timeAssign(k);
        }
        // DC and Nyquist stay real
        rot[0] = rot[static_cast<size_t>(bins - 1)] = 0.0;

        // Moved content: content at local time tau goes to rScale * tau, where the synthesis window
        // has another value than the analysis window had. Re-weighting it to the synthesis window
        // (w(rScale tau) / w(tau)) makes the overlap-add of a moved hit sum to one, and drops what
        // would land outside the frame.
        for (int k = 0; k < bins; ++k) amp[static_cast<size_t>(k)] = 1.0;
        if (tune.ampMode != 0 && tune.gamma != 0.0 && rScale != 1.0) {
            for (int k = 1; k < bins - 1; ++k) {
                const size_t u = static_cast<size_t>(k);
                if (tune.ampMode == 2 && viaFreq[u] == 0) continue;
                if (logP[u] < logTol) continue;
                const double wa = hannAt(tau[u]);
                double g = wa > 1e-3 ? hannAt(rScale * tau[u]) / wa : 1.0;
                g = std::min(g, 4.0);
                amp[u] = tune.gamma == 1.0 ? g : std::pow(g, tune.gamma);
            }
        }

        // synthesis
        const int64_t s0 = m * hopS - N / 2;
        for (int64_t q = yZeroed; q < s0 + N; ++q)
            for (int ch = 0; ch < channels; ++ch) yRing[ch][static_cast<size_t>(q & yMask)] = 0.0f;
        yZeroed = std::max(yZeroed, s0 + N);
        for (int k = 0; k < bins; ++k) {
            const size_t u = static_cast<size_t>(k);
            tInc[u] = std::cos(rot[u]) * amp[u];  // reuse as the rotation's cos / sin
            fInc[u] = std::sin(rot[u]) * amp[u];
        }
        for (int ch = 0; ch < channels; ++ch) {
            const double* xr = re[ch].data();
            const double* xi = im[ch].data();
            for (int k = 0; k < bins; ++k) {
                const double cr = tInc[static_cast<size_t>(k)], sr = fInc[static_cast<size_t>(k)];
                yRe[static_cast<size_t>(k)] = xr[k] * cr - xi[k] * sr;
                yIm[static_cast<size_t>(k)] = xr[k] * sr + xi[k] * cr;
            }
            fft.inverse(yRe.data(), yIm.data(), frame.data());
            float* yr = yRing[ch].data();
            for (int i = 0; i < N; ++i)
                yr[(s0 + i) & yMask] += static_cast<float>(frame[static_cast<size_t>(i)] * win[static_cast<size_t>(i)] * olaGain);
            std::swap(re[ch], prevRe[ch]);
            std::swap(im[ch], prevIm[ch]);
        }
        std::swap(P, prevP);
        std::swap(logP, prevLogP);
        std::swap(rot, rotPrev);
        prevC = c;
        havePrev = true;
        ++frameM;
    }

    void process(const float* const* in, float* const* out, int numSamples) {
        for (int i = 0; i < numSamples; ++i) {
            for (int ch = 0; ch < channels; ++ch) {
                float x = in[ch][i];
                if (!std::isfinite(x)) x = 0.0f;
                inRing[ch][static_cast<size_t>(pos & inMask)] = x;
            }
            const int64_t n = pos++;
            if (bypass) {
                for (int ch = 0; ch < channels; ++ch)
                    out[ch][i] = inRing[ch][static_cast<size_t>((n - latency) & inMask)];
                continue;
            }

            while (centre(frameM) + N / 2 <= pos) runFrame();

            // resample the stretched stream at ratio * (n - latency)
            const double p = ratio * static_cast<double>(n - latency);
            const int64_t j0 = static_cast<int64_t>(std::ceil(p - halfWidth));
            const int64_t j1 = static_cast<int64_t>(std::floor(p + halfWidth));
            int cnt = 0;
            const double scale = fc * kKernelRes;
            const int last = kKernelZeros * kKernelRes;
            for (int64_t j = j0; j <= j1; ++j) {
                const double u = std::fabs(p - static_cast<double>(j)) * scale;
                const int iu = static_cast<int>(u);
                double k = 0.0;
                if (iu < last) {
                    const double f = u - iu;
                    k = kernel[static_cast<size_t>(iu)] + f * (kernel[static_cast<size_t>(iu + 1)] - kernel[static_cast<size_t>(iu)]);
                }
                taps[static_cast<size_t>(cnt++)] = k;
            }
            for (int ch = 0; ch < channels; ++ch) {
                const float* yr = yRing[ch].data();
                double sum = 0.0;
                for (int q = 0; q < cnt; ++q) sum += taps[static_cast<size_t>(q)] * yr[(j0 + q) & yMask];
                out[ch][i] = static_cast<float>(sum * fc);
            }
        }
    }
};

MusicShifter::MusicShifter() : impl(new Impl) {}
MusicShifter::~MusicShifter() { delete impl; }

void MusicShifter::prepare(double sampleRate, int numChannels, int /*maxBlockSize*/) {
    impl->configure(sampleRate, numChannels);
}

void MusicShifter::reset() {
    if (impl->prepared) impl->resetStream();
}

// Changing the setting restarts the stream (the delay line and the stretch state are cleared),
// so call it before feeding a file. Setting the same value again does nothing.
void MusicShifter::setSemitones(int semitones) {
    const int s = std::clamp(semitones, -12, 12);
    if (s == impl->semis) return;
    impl->semis = s;
    if (impl->prepared) impl->applySemitones();
}

void MusicShifter::process(const float* const* in, float* const* out, int numSamples) {
    if (!impl->prepared) {
        for (int ch = 0; ch < impl->channels; ++ch)
            for (int i = 0; i < numSamples; ++i) out[ch][i] = 0.0f;
        return;
    }
    impl->process(in, out, numSamples);
}

int MusicShifter::latencySamples() const { return impl->latency; }

}  // namespace singdsp
