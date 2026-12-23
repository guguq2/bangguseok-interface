// ToneMatcher - automatic tone matching (phase 5). See singdsp.h.
//
//   frames:  ~43 ms Hann (2048 at 48 kHz), 50 % overlap, zero-padded 2x FFT (11.7 Hz bins)
//   voicing: normalised autocorrelation divided by the window's own autocorrelation (Boersma 1993,
//            as in Praat), a local maximum at a lag of 2 ... 16.7 ms (F0 60 ... 500 Hz) of >= 0.5
//            that stands >= 0.3 above the lowest value before it; among several, the best after a
//            small octave cost (0.02 per octave of lag, against period doubling). Noise (white, pink,
//            fans, hum-free rumble) has no such peak.
//   speech:  voiced frames at or above the gate threshold, or, for a quiet voice, at or above the
//            loudest frames' level (95th percentile) - 20 dB, whichever is lower, but never below
//            -55 dBFS (a voice that quiet is mostly the microphone's own noise: refused). Spectra are kept summed per 1 dB of frame level, so the threshold can be
//            chosen at the end. Only sums stay in memory, never the sound.
//   noise:   from the frames that are not speech (unvoiced and over 6 dB under the speech level):
//            their lower quartile level is the floor, their mean spectrum (up to the floor + 6 dB) masks the
//            bands (a band is used only where the voice is at least 10 dB above it). With under
//            0.5 s of such frames (talking without pauses) there is no floor: the voicing strength
//            decides (median autocorrelation peak >= 0.9, about 10 dB SNR) and nothing is masked.
//   LTAS:    1/3-octave band levels (31 bands) of the voiced frames' mean power spectrum. Where a
//            third is narrower than two harmonics (a high voice at low frequencies), its level is
//            the power density over 2 x F0 around it times the third's width, and the band is
//            placed at the power-weighted (log) frequency of what it holds; the fit below uses that
//            frequency, so a sparse harmonic between two band centres is not misread.
//   target:  the Byrne et al. (1994) LTASS shape (tone_design.h), third-octave band levels. The
//            paper finds male and female spectra close from 250 Hz to 5 kHz and the male one higher
//            at low frequencies (its lower F0). So for a higher voice the bands at and below 160 Hz
//            are lowered (our own approximation, -3 ... -12 dB), blended in by the median F0 from
//            nothing at 150 Hz to all of it at 180 Hz.
//   fit:     d_k = target_k - LTAS_k on the bands that carry speech (>= 0.85 F0, <= 12.5 kHz, within
//            50 dB of the strongest band, 10 dB over the noise). Least squares d_k ~ c + sum_b g_b
//            S_b(k), where S_b(k) is what the processed filter at its frequency / Q does to band
//            level k of this voice (its power gain averaged over the bins of that level, weighted by
//            the voice's spectrum; per dB, secant at the gain found, one refinement) and c a free
//            level offset, with a small
//            ridge on g that grows for a band the used bands hardly reach (e.g. the 12 kHz shelf
//            when the top is under the noise): such a band stays near 0 instead of following noise.
//   result:  65 % of the fitted gains (a measured LTAS also carries the room, the microphone
//            position and the talker's habits; correcting all of it overshoots, and a partial
//            correction is the usual practice for "match EQ" tools), clamped to +-6 dB.
//   refusal: less than 2 s of speech frames, or their median level less than 12 dB above the noise
//            floor (or, with no floor measured, voicing weaker than 0.9).
#include "singdsp/singdsp.h"

#include "small_fft.h"
#include "tone_design.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace singdsp {

namespace {
constexpr float kShare = 0.65f;
constexpr float kMaxDb = 6.0f;
constexpr double kMinVoicedSec = 2.0;
constexpr double kMinSnrDb = 12.0;
constexpr double kMinNoiseSec = 0.5;   // non-speech frames needed to measure a noise floor
constexpr double kMinVoicing = 0.9;    // without them: voicing strength this clean (about 10 dB SNR)
constexpr double kFloorDb = -90.0;      // nothing quieter is analysed (noise estimate down to here)
constexpr double kMinSpeechDb = -55.0;  // speech frames are at least this loud (quieter: "too quiet")
constexpr int kLevelBins = 92;          // 1 dB classes, -90 ... +2 dBFS

// high: 0 = the low-voice target, 1 = the high-voice target (our own approximation: less energy
// below a higher F0), blended in between
double targetAt(double hz, double high) {
    double db = tone::ltassDb(hz);
    double cut = 0.0;
    if (hz <= 90.0) cut = 12.0;
    else if (hz <= 112.0) cut = 9.0;
    else if (hz <= 140.0) cut = 6.0;
    else if (hz <= 180.0) cut = 3.0;
    return db - high * cut;
}

// weight of the high-voice target for a median F0: 0 up to 150 Hz, 1 from 180 Hz, linear between
double highWeight(double f0) { return std::clamp((f0 - 150.0) / 30.0, 0.0, 1.0); }

int levelBin(double db) { return std::clamp((int) std::floor(db - kFloorDb), 0, kLevelBins - 1); }
}  // namespace

double ToneMatcher::thirdOctaveHz(int k) { return 1000.0 * std::pow(2.0, (k - 17) / 3.0); }

double ToneMatcher::targetDb(int k, bool highVoice) { return targetAt(thirdOctaveHz(k), highVoice ? 1.0 : 0.0); }

struct ToneMatcher::Impl {
    double fs = 48000.0;
    int N = 2048, hop = 1024, filled = 0, sinceHop = 0;
    long long samples = 0;
    float gateDb = -45.0f;
    detail::SmallFft fft;   // 2N
    std::vector<double> ring, win, winAc, pw;
    std::vector<double> voicedAcc, quietAcc;   // [level class][bin], summed power spectra
    std::vector<int> voicedCount, quietCount;  // frames per level class
    std::vector<std::complex<double>> buf;
    std::vector<float> levels, f0s, vlevels, vstr, ulevels;   // every frame's level; voiced: F0, level, voicing; unvoiced: level
    size_t nUnvoiced = 0;
    size_t nLevels = 0, nVoiced = 0;
    int lagMin = 96, lagMax = 800;

    void frame();
    double* row(std::vector<double>& acc, int cls) { return acc.data() + (size_t) cls * (size_t) (N + 1); }
};

ToneMatcher::ToneMatcher() : impl(new Impl()) { prepare(48000.0); }
ToneMatcher::~ToneMatcher() { delete impl; }

void ToneMatcher::prepare(double sampleRate) {
    auto& m = *impl;
    m.fs = sampleRate > 0 ? sampleRate : 48000.0;
    m.N = 512;
    while (m.N < 0.04 * m.fs) m.N <<= 1;
    m.hop = m.N / 2;
    m.fft.init(2 * m.N);
    m.ring.assign((size_t) m.N, 0.0);
    m.win.resize((size_t) m.N);
    for (int i = 0; i < m.N; ++i) m.win[(size_t) i] = 0.5 - 0.5 * std::cos(2.0 * tone::kPi * (i + 0.5) / m.N);
    m.lagMin = (int) std::floor(m.fs / 500.0);
    m.lagMax = std::min((int) std::ceil(m.fs / 60.0), m.N / 2);
    m.winAc.assign((size_t) m.lagMax + 2, 0.0);
    double w0 = 0.0;
    for (int i = 0; i < m.N; ++i) w0 += m.win[(size_t) i] * m.win[(size_t) i];
    for (int l = 0; l <= m.lagMax + 1; ++l) {
        double s = 0.0;
        for (int i = 0; i + l < m.N; ++i) s += m.win[(size_t) i] * m.win[(size_t) (i + l)];
        m.winAc[(size_t) l] = s / w0;
    }
    m.pw.assign((size_t) m.N + 1, 0.0);
    m.voicedAcc.assign((size_t) kLevelBins * (size_t) (m.N + 1), 0.0);
    m.quietAcc.assign((size_t) kLevelBins * (size_t) (m.N + 1), 0.0);
    m.voicedCount.assign(kLevelBins, 0);
    m.quietCount.assign(kLevelBins, 0);
    m.buf.assign((size_t) (2 * m.N), {});
    const size_t cap = (size_t) (120.0 * m.fs / m.hop) + 4;   // two minutes of frames
    m.levels.assign(cap, 0.0f);
    m.f0s.assign(cap, 0.0f);
    m.vlevels.assign(cap, 0.0f);
    m.vstr.assign(cap, 0.0f);
    m.ulevels.assign(cap, 0.0f);
    reset();
}

void ToneMatcher::reset() {
    auto& m = *impl;
    std::fill(m.ring.begin(), m.ring.end(), 0.0);
    std::fill(m.voicedAcc.begin(), m.voicedAcc.end(), 0.0);
    std::fill(m.quietAcc.begin(), m.quietAcc.end(), 0.0);
    std::fill(m.voicedCount.begin(), m.voicedCount.end(), 0);
    std::fill(m.quietCount.begin(), m.quietCount.end(), 0);
    m.filled = m.sinceHop = 0;
    m.samples = 0;
    m.nLevels = m.nVoiced = m.nUnvoiced = 0;
}

void ToneMatcher::setGateDb(float thresholdDb) { impl->gateDb = std::isfinite(thresholdDb) ? thresholdDb : -45.0f; }

double ToneMatcher::secondsHeard() const { return impl->samples / impl->fs; }
double ToneMatcher::voicedSeconds() const { return impl->nVoiced * (double) impl->hop / impl->fs; }

void ToneMatcher::push(const float* x, int n) {
    auto& m = *impl;
    for (int i = 0; i < n; ++i) {
        const float v = std::isfinite(x[i]) ? x[i] : 0.0f;
        m.ring[(size_t) m.filled] = v;
        m.filled = (m.filled + 1) % m.N;
        ++m.samples;
        if (++m.sinceHop >= m.hop && m.samples >= m.N) {
            m.sinceHop = 0;
            m.frame();
        }
    }
}

void ToneMatcher::Impl::frame() {
    double ms = 0.0;
    for (int k = 0; k < N; ++k) {
        const double v = ring[(size_t) ((filled + k) % N)];
        ms += v * v;
        buf[(size_t) k] = {v * win[(size_t) k], 0.0};
    }
    for (int k = N; k < 2 * N; ++k) buf[(size_t) k] = {};
    const double levelDb = 10.0 * std::log10(ms / N + 1e-20);
    if (nLevels >= levels.size()) return;   // past two minutes: nothing more is counted
    levels[nLevels++] = (float) levelDb;
    if (levelDb < kFloorDb) return;
    const int cls = levelBin(levelDb);

    fft.transform(buf.data());
    for (int k = 0; k <= N; ++k) pw[(size_t) k] = std::norm(buf[(size_t) k]);
    // autocorrelation = inverse FFT of the power spectrum (conjugate trick; the power is real)
    for (int k = 0; k < 2 * N; ++k) buf[(size_t) k] = {std::norm(buf[(size_t) k]), 0.0};
    fft.transform(buf.data());
    const double r0 = buf[0].real();
    bool voiced = false;
    double lag = 0.0, strength = 0.0;
    if (r0 > 0.0) {
        auto r = [&](int l) { return buf[(size_t) l].real() / r0 / winAc[(size_t) l]; };
        double best = -1.0, bestScore = -1e9, lowBefore = 1.0, runMin = 1.0;
        int bestLag = -1;
        for (int l = 1; l <= lagMax; ++l) {
            const double v = r(l);
            if (l >= lagMin && l < lagMax) {
                const double prev = r(l - 1), next = r(l + 1);
                const double score = v - 0.02 * std::log2((double) l / lagMin);
                if (v >= prev && v > next && score > bestScore) {
                    bestScore = score;
                    best = v;
                    bestLag = l;
                    lowBefore = runMin;
                }
            }
            runMin = std::min(runMin, v);
        }
        if (bestLag > 0 && best >= 0.5 && best - lowBefore >= 0.3) {
            voiced = true;
            strength = best;
            const double a = r(bestLag - 1), b = r(bestLag), c = r(bestLag + 1);
            const double den = a - 2.0 * b + c;
            lag = bestLag + (den != 0.0 ? 0.5 * (a - c) / den : 0.0);
        }
    }
    auto& acc = voiced ? voicedAcc : quietAcc;
    double* rw = row(acc, cls);
    for (int k = 0; k <= N; ++k) rw[k] += pw[(size_t) k];
    if (voiced) {
        ++voicedCount[(size_t) cls];
        f0s[nVoiced] = (float) (fs / lag);
        vlevels[nVoiced] = (float) levelDb;
        vstr[nVoiced] = (float) strength;
        ++nVoiced;
    } else {
        ++quietCount[(size_t) cls];
        ulevels[nUnvoiced++] = (float) levelDb;
    }
}

static float percentile(std::vector<float> v, double p) {
    if (v.empty()) return 0.0f;
    const size_t i = std::min(v.size() - 1, (size_t) (p * (double) v.size()));
    std::nth_element(v.begin(), v.begin() + (long) i, v.end());
    return v[i];
}

// solve m x = v (n <= 6) by Gaussian elimination with pivoting
static bool solve(double m[6][6], double v[6], int n, double x[6]) {
    for (int c = 0; c < n; ++c) {
        int p = c;
        for (int r = c + 1; r < n; ++r)
            if (std::abs(m[r][c]) > std::abs(m[p][c])) p = r;
        if (std::abs(m[p][c]) < 1e-12) return false;
        if (p != c) {
            for (int k = 0; k < n; ++k) std::swap(m[c][k], m[p][k]);
            std::swap(v[c], v[p]);
        }
        for (int r = c + 1; r < n; ++r) {
            const double f = m[r][c] / m[c][c];
            for (int k = c; k < n; ++k) m[r][k] -= f * m[c][k];
            v[r] -= f * v[c];
        }
    }
    for (int r = n - 1; r >= 0; --r) {
        double s = v[r];
        for (int k = r + 1; k < n; ++k) s -= m[r][k] * x[k];
        x[r] = s / m[r][r];
    }
    return true;
}

ToneMatchResult ToneMatcher::result(const ToneParams& current) const {
    const auto& m = *impl;
    ToneMatchResult res;
    res.share = kShare;
    if (m.nLevels == 0) { res.status = ToneMatchResult::Status::TooLittleVoice; return res; }
    const std::vector<float> all(m.levels.begin(), m.levels.begin() + (long) m.nLevels);
    // speech threshold: the gate, or 20 dB under the loudest frames when that is lower
    const double thr = std::max(kMinSpeechDb, std::min((double) m.gateDb, (double) percentile(all, 0.95) - 20.0));
    std::vector<float> f0, lv, vs;
    for (size_t i = 0; i < m.nVoiced; ++i)
        if (m.vlevels[i] >= thr) { f0.push_back(m.f0s[i]); lv.push_back(m.vlevels[i]); vs.push_back(m.vstr[i]); }
    res.voicedSeconds = (float) (f0.size() * (double) m.hop / m.fs);
    res.f0Hz = percentile(f0, 0.5);
    res.speechDb = percentile(lv, 0.5);
    const double high = highWeight(res.f0Hz);
    res.highVoice = high >= 0.5;
    if (res.voicedSeconds < kMinVoicedSec) { res.status = ToneMatchResult::Status::TooLittleVoice; return res; }
    // noise floor from the frames that are not speech: unvoiced and quieter than the speech
    // (pauses, breaths, the room). Someone who talks without pauses leaves too few of them: then
    // the noise is judged by how clean the voicing is (a harmonic voice in noise loses its
    // autocorrelation peak: about 0.9 at 10 dB SNR).
    std::vector<float> quiet;
    for (size_t i = 0; i < m.nUnvoiced; ++i)
        if (m.ulevels[i] < res.speechDb - 6.0f) quiet.push_back(m.ulevels[i]);
    const bool haveNoise = quiet.size() * (double) m.hop / m.fs >= kMinNoiseSec;
    if (haveNoise) {
        res.noiseDb = std::max(-120.0f, percentile(quiet, 0.25));
        if (res.speechDb - res.noiseDb < kMinSnrDb) { res.status = ToneMatchResult::Status::TooNoisy; return res; }
    } else {
        res.noiseDb = -120.0f;
        if (percentile(vs, 0.5) < kMinVoicing) { res.status = ToneMatchResult::Status::TooNoisy; return res; }
    }

    // ---- summed spectra: speech (voiced, level >= thr), noise (quiet frames up to P10 + 6 dB)
    std::vector<double> S((size_t) m.N + 1, 0.0), Z((size_t) m.N + 1, 0.0);
    double nS = 0.0, nZ = 0.0;
    const int fromCls = levelBin(thr), quietTo = haveNoise ? levelBin(res.noiseDb + 6.0) : -1;
    for (int c = 0; c < kLevelBins; ++c) {
        // the class holding thr counts by its frames' share above thr (1 dB classes: close enough)
        if (c >= fromCls && m.voicedCount[(size_t) c] > 0) {
            const double* r = m.voicedAcc.data() + (size_t) c * (size_t) (m.N + 1);
            for (int k = 0; k <= m.N; ++k) S[(size_t) k] += r[k];
            nS += m.voicedCount[(size_t) c];
        }
        if (c <= quietTo && m.quietCount[(size_t) c] > 0) {
            const double* r = m.quietAcc.data() + (size_t) c * (size_t) (m.N + 1);
            for (int k = 0; k <= m.N; ++k) Z[(size_t) k] += r[k];
            nZ += m.quietCount[(size_t) c];
        }
    }
    if (nS <= 0.0) { res.status = ToneMatchResult::Status::TooLittleVoice; return res; }

    // ---- LTAS, 1/3 octave band levels; window at least 2 x F0 wide (see the top)
    constexpr int K = ToneMatchResult::kThirds;
    const double binHz = m.fs / (2.0 * m.N);
    double L[K], T[K], Nz[K], F[K];
    int B0[K], B1[K];
    bool use[K];
    double lmax = -1e9;
    for (int k = 0; k < K; ++k) {
        const double fc = thirdOctaveHz(k);
        const double third = fc * (std::pow(2.0, 1.0 / 6.0) - std::pow(2.0, -1.0 / 6.0));
        const double width = std::max(third, 2.0 * res.f0Hz);
        double lo = fc * std::pow(2.0, -1.0 / 6.0), hi = fc * std::pow(2.0, 1.0 / 6.0);
        if (width > third) { lo = std::max(binHz, fc - width / 2.0); hi = lo + width; }
        const int b0 = std::clamp((int) std::ceil(lo / binHz), 1, m.N), b1 = std::clamp((int) std::floor(hi / binHz), b0, m.N);
        double s = 0.0, z = 0.0, wl = 0.0;
        for (int b = b0; b <= b1; ++b) {
            s += S[(size_t) b];
            z += Z[(size_t) b];
            wl += S[(size_t) b] * std::log(b * binHz);
        }
        const double bins = b1 - b0 + 1, scale = third / (bins * binHz);   // density x the third's width
        L[k] = 10.0 * std::log10(s * scale / nS + 1e-30);
        Nz[k] = nZ > 0.0 ? 10.0 * std::log10(z * scale / nZ + 1e-30) : -1e9;
        F[k] = s > 0.0 ? std::exp(wl / s) : fc;
        B0[k] = b0;
        B1[k] = b1;
        T[k] = targetAt(F[k], high);
        lmax = std::max(lmax, L[k]);
    }
    int nUse = 0;
    for (int k = 0; k < K; ++k) {
        const double fc = thirdOctaveHz(k);
        use[k] = fc >= std::max(63.0, 0.85 * res.f0Hz) && fc <= std::min(12500.0, 0.45 * m.fs) && L[k] >= lmax - 50.0
                 && L[k] >= Nz[k] + 10.0;
        res.used[(size_t) k] = use[k];
        nUse += use[k] ? 1 : 0;
    }
    if (nUse < 8) { res.status = ToneMatchResult::Status::TooLittleVoice; return res; }

    // ---- least squares: unknowns g1 ... g5 (bands 1 ... 5) and c
    ToneParams probe = current;
    probe.bypass = false;
    probe.bands[0].on = false;
    for (int b = 1; b < ToneParams::kBands; ++b) { probe.bands[(size_t) b].on = true; probe.bands[(size_t) b].gainDb = 0.0f; }
    double g[5] = {0, 0, 0, 0, 0};
    for (int pass = 0; pass < 2; ++pass) {
        double Sb[5][K];
        for (int b = 0; b < 5; ++b) {
            // what the band does to each measured band level: its power gain averaged over the bins
            // that make up that level, weighted by the voice's own spectrum there (exact for the
            // measured voice, also where a band holds only one or two harmonics)
            const auto& tb = probe.bands[(size_t) b + 1];
            const double at = std::abs(g[b]) > 0.5 ? std::clamp(g[b], -12.0, 12.0) : 6.0;
            const tone::Biquad q = tone::design(ToneParams::kind(b + 1), tb.freqHz, at, tb.q, m.fs);
            for (int k = 0; k < K; ++k) {
                Sb[b][k] = 0.0;
                if (!use[k]) continue;
                double num = 0.0, den = 0.0;
                for (int i = B0[k]; i <= B1[k]; ++i) {
                    num += S[(size_t) i] * q.mag2(i * binHz, m.fs);
                    den += S[(size_t) i];
                }
                Sb[b][k] = den > 0.0 ? 10.0 * std::log10(num / den) / at : VoiceTone::bandResponseDb(probe, b + 1, F[k], m.fs) / at;
            }
        }
        double M[6][6] = {}, v[6] = {}, x[6] = {};
        for (int k = 0; k < K; ++k) {
            if (!use[k]) continue;
            double rowv[6];
            for (int b = 0; b < 5; ++b) rowv[b] = Sb[b][k];
            rowv[5] = 1.0;
            const double d = T[k] - L[k];
            for (int r = 0; r < 6; ++r) {
                v[r] += rowv[r] * d;
                for (int c = 0; c < 6; ++c) M[r][c] += rowv[r] * rowv[c];
            }
        }
        for (int b = 0; b < 5; ++b) M[b][b] += 0.05 + 0.5 * std::max(0.0, 1.0 - M[b][b]);
        if (!solve(M, v, 6, x)) { res.status = ToneMatchResult::Status::TooLittleVoice; return res; }
        for (int b = 0; b < 5; ++b) g[b] = x[b];
    }
    ToneParams applied = probe;
    for (int b = 0; b < 5; ++b) {
        res.rawDb[(size_t) b + 1] = (float) g[b];
        const float a = std::clamp((float) std::round(kShare * g[b] * 10.0) / 10.0f, -kMaxDb, kMaxDb);
        res.gainDb[(size_t) b + 1] = a;
        applied.bands[(size_t) b + 1].gainDb = a;
    }
    // ---- before / after: difference to the target, level-aligned on the used bands
    double off0 = 0.0, off1 = 0.0;
    double E[K];
    for (int k = 0; k < K; ++k) E[k] = VoiceTone::responseDb(applied, F[k], m.fs);
    for (int k = 0; k < K; ++k)
        if (use[k]) { off0 += L[k] - T[k]; off1 += L[k] + E[k] - T[k]; }
    off0 /= nUse;
    off1 /= nUse;
    for (int k = 0; k < K; ++k) {
        res.beforeDb[(size_t) k] = (float) (L[k] - T[k] - off0);
        res.afterDb[(size_t) k] = (float) (L[k] + E[k] - T[k] - off1);
    }
    res.status = ToneMatchResult::Status::Ok;
    return res;
}

}  // namespace singdsp
