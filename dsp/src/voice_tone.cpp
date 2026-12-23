// VoiceTone - vocal EQ for the voice line (phase 5). See singdsp.h and tone_design.h.
//
// Chain per channel: low cut (Butterworth high-pass, 1 or 2 RBJ sections) -> low shelf ->
// three bells -> high shelf -> level correction; a global "compare" (bypass) crossfades to the
// dry signal. All biquads run in direct form I (double): DF1 keeps no state scaled by the
// coefficients, so coefficients may move while it runs.
//
// Changes glide: frequency (log), gain (dB) and Q (log) follow a one-pole (tau 7 ms, ~95 % in
// 20 ms, settles exactly). While a band moves, its filter is designed again every 64 samples and
// the five coefficients are interpolated linearly sample by sample between two designs; the
// stable (a1, a2) region is a convex triangle, so the straight line between two stable designs
// stays stable. Turning a shelf / bell off glides its gain to 0 dB; the low cut and the compare
// switch crossfade (20 ms linear). A shelf / bell sitting at exactly 0 dB is skipped; its DF1
// history then holds the input twice over (x history = y history), which is what an identity
// filter would hold, so it can start moving again without a step.
//
// Level correction ("autoLevel"): BS.1770 K-weighted loudness of the voice after the EQ is kept
// equal to before. The EQ is linear, so the loudness ratio is sum_k S_k K_k |H_k|^2 / sum_k S_k K_k,
// with S the short-term (3 s) average power spectrum of the input (Hann frames, 50 % overlap,
// frames below -70 dBFS skipped as in the BS.1770 absolute gate), K the K-weighting power and H
// the EQ. Computed from the spectrum, the correction follows an EQ change at once (no 3 s lag of
// a measured output level, no pumping between vowels and consonants).
#include "singdsp/singdsp.h"

#include "param_box.h"
#include "small_fft.h"
#include "tone_design.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <vector>

namespace singdsp {

using tone::Biquad;

// ---------------------------------------------------------------- ToneParams
// Default band frequencies follow the usual vocal EQ zones (mixing practice, e.g. Owsinski,
// "The Mixing Engineer's Handbook"; Izhaki, "Mixing Audio"): low cut 80 Hz (rumble, handling and
// plosive thumps below the voice), 120 Hz low shelf (chest / close-mic proximity boom),
// 300 Hz bell (body vs. "mud", 200 ... 500 Hz), 1.2 kHz bell (nasal / boxy, 0.8 ... 1.5 kHz),
// 4 kHz bell (presence and consonant clarity, 2.5 ... 6 kHz, near the ear-canal resonance),
// 12 kHz high shelf ("air" above 10 kHz).
ToneBand ToneParams::defaultBand(int band) {
    static const ToneBand d[kBands] = {
        {false, 80.0f, 0.0f, 0.71f}, {true, 120.0f, 0.0f, 0.71f}, {true, 300.0f, 0.0f, 1.0f},
        {true, 1200.0f, 0.0f, 1.2f}, {true, 4000.0f, 0.0f, 1.0f}, {true, 12000.0f, 0.0f, 0.71f},
    };
    return d[std::clamp(band, 0, kBands - 1)];
}

ToneParams::ToneParams() {
    for (int i = 0; i < kBands; ++i) bands[(size_t) i] = defaultBand(i);
}

ToneBandKind ToneParams::kind(int band) {
    if (band <= 0) return ToneBandKind::LowCut;
    if (band == 1) return ToneBandKind::LowShelf;
    if (band >= kBands - 1) return ToneBandKind::HighShelf;
    return ToneBandKind::Bell;
}

static float finiteOr(float v, float d) { return std::isfinite(v) ? v : d; }

void ToneParams::clamp() {
    lowCutSlope = lowCutSlope >= 18 ? 24 : 12;
    for (int i = 0; i < kBands; ++i) {
        auto& b = bands[(size_t) i];
        const auto d = defaultBand(i);
        const auto k = kind(i);
        b.freqHz = std::clamp(finiteOr(b.freqHz, d.freqHz), 20.0f, k == ToneBandKind::LowCut ? 300.0f : 20000.0f);
        b.gainDb = k == ToneBandKind::LowCut ? 0.0f : std::clamp(finiteOr(b.gainDb, 0.0f), -12.0f, 12.0f);
        b.q = k == ToneBandKind::LowCut ? d.q
                                        : std::clamp(finiteOr(b.q, d.q), 0.3f, k == ToneBandKind::Bell ? 8.0f : 2.0f);
    }
}

bool ToneParams::isNeutral() const {
    if (bypass) return true;
    if (bands[0].on) return false;
    for (int i = 1; i < kBands; ++i)
        if (bands[(size_t) i].on && bands[(size_t) i].gainDb != 0.0f) return false;
    return true;
}

// ---------------------------------------------------------------- responses
namespace {

constexpr double kQ12 = 0.70710678118654752;
constexpr double kQ24a = 0.54119610014619698, kQ24b = 1.30656296487637652;

// what one band does at its settings (lowCut: product of its sections)
double bandDb(const ToneParams& p, int i, double hz, double fs, int how /*0 processed, 1 cookbook, 2 analog*/) {
    const auto& b = p.bands[(size_t) i];
    const auto k = ToneParams::kind(i);
    if (!b.on) return 0.0;
    if (k == ToneBandKind::LowCut) {
        const double qs[2] = {p.lowCutSlope == 24 ? kQ24a : kQ12, kQ24b};
        double db = 0.0;
        for (int s = 0; s < (p.lowCutSlope == 24 ? 2 : 1); ++s) {
            if (how == 2) db += 20.0 * std::log10(std::abs(tone::analog(k, 1.0, qs[s], hz / b.freqHz)));
            else db += 10.0 * std::log10(tone::cookbook(k, b.freqHz, 0.0, qs[s], fs).mag2(hz, fs));
        }
        return db;
    }
    if (b.gainDb == 0.0f) return 0.0;
    if (how == 2) return 20.0 * std::log10(std::abs(tone::analog(k, tone::dbToA(b.gainDb), b.q, hz / b.freqHz)));
    const Biquad q = how == 0 ? tone::design(k, b.freqHz, b.gainDb, b.q, fs) : tone::cookbook(k, b.freqHz, b.gainDb, b.q, fs);
    return 10.0 * std::log10(q.mag2(hz, fs));
}

double totalDb(const ToneParams& p, double hz, double fs, int how) {
    double db = 0.0;
    for (int i = 0; i < ToneParams::kBands; ++i) db += bandDb(p, i, hz, fs, how);
    return db;
}

}  // namespace

double VoiceTone::responseDb(const ToneParams& p, double hz, double sampleRate) { return totalDb(p, hz, sampleRate, 0); }
double VoiceTone::bilinearResponseDb(const ToneParams& p, double hz, double sampleRate) {
    return totalDb(p, hz, sampleRate, 1);
}
double VoiceTone::analogResponseDb(const ToneParams& p, double hz) { return totalDb(p, hz, 48000.0, 2); }
double VoiceTone::bandResponseDb(const ToneParams& p, int band, double hz, double sampleRate) {
    return bandDb(p, band, hz, sampleRate, 0);
}

void VoiceTone::responseCurveDb(const ToneParams& p, const double* hz, double* outDb, int count, double sampleRate) {
    Biquad q[ToneParams::kBands + 1];
    int nq = 0;
    for (int i = 1; i < ToneParams::kBands; ++i) {
        const auto& b = p.bands[(size_t) i];
        if (b.on && b.gainDb != 0.0f) q[nq++] = tone::design(ToneParams::kind(i), b.freqHz, b.gainDb, b.q, sampleRate);
    }
    if (p.bands[0].on) {
        q[nq++] = tone::cookbook(ToneBandKind::LowCut, p.bands[0].freqHz, 0.0, p.lowCutSlope == 24 ? kQ24a : kQ12, sampleRate);
        if (p.lowCutSlope == 24) q[nq++] = tone::cookbook(ToneBandKind::LowCut, p.bands[0].freqHz, 0.0, kQ24b, sampleRate);
    }
    for (int k = 0; k < count; ++k) {
        double m2 = 1.0;
        for (int i = 0; i < nq; ++i) m2 *= q[i].mag2(hz[k], sampleRate);
        outDb[k] = 10.0 * std::log10(m2);
    }
}

// ---------------------------------------------------------------- VoiceTone
namespace {

constexpr int kSeg = 64;   // samples between two designs while a band moves (1.3 ms at 48 kHz; 32 measured no cleaner)

struct Glide {
    double v = 0.0, t = 0.0, eps = 1e-5;
    bool moving() const { return v != t; }
    void step(double c) {
        if (v == t) return;
        v += (t - v) * c;
        if (std::abs(t - v) <= eps) v = t;
    }
};

struct Df1 {
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
};

// one shelf / bell, or one low-cut section
struct Section {
    Biquad from, to;   // coefficients at the start / end of the current segment
    Df1 st[2];
};

// linear ramp 0 ... 1
struct Ramp {
    double v = 0.0, step = 0.0;
    bool on = false;
    bool idle() const { return v == (on ? 1.0 : 0.0); }
    double next() {
        if (on && v < 1.0) v = std::min(1.0, v + step);
        else if (!on && v > 0.0) v = std::max(0.0, v - step);
        return v;
    }
};

}  // namespace

struct VoiceTone::Impl {
    double fs = 48000.0;
    int maxBlock = 512, channels = 1;
    detail::ParamBox<ToneParams> box;
    ToneParams p;          // last applied
    bool fresh = true;     // nothing processed yet: the first parameters apply at once

    // shelves / bells (index 1 ... 5): glides of log f, dB, log Q
    Glide lf[ToneParams::kBands], g[ToneParams::kBands], lq[ToneParams::kBands];
    Section sec[ToneParams::kBands];
    bool live[ToneParams::kBands] = {};   // filter running (gain not exactly 0, or moving)
    // low cut: two sections, frequency glide, crossfade, slope in use
    Section cut[2];
    Glide cutLf;
    Ramp cutMix;
    int cutSlope = 12;
    // compare (bypass): wet share
    Ramp wet;
    // level correction
    double makeup = 1.0, makeupMid = 1.0, makeupTarget = 1.0, makeupCoef = 0.0;   // two one-poles in a row
    double glideCoef = 0.0;   // per segment (kSeg samples)
    // segments lie on a fixed grid of kSeg samples that runs on across blocks (a segment cut by a
    // block's end goes on in the next block), so the glides do not depend on the block size
    int segPos = 0;
    bool cutWarm = false;     // the low cut's segment designs (cut[].from / to) are current
    // per-block buffers
    std::vector<double> dry[2], work[2], hp[2];
    // ---- loudness analysis
    detail::SmallFft fft;
    int N = 1024, hop = 512, filled = 0, sinceHop = 0;
    std::vector<double> ring, win, spec, kw, h2;
    std::vector<std::complex<double>> buf;
    double frames = 0.0, alpha = 0.0;
    bool h2Dirty = true;

    void designTargetsH2();
    void startSegment(int band);
    void processBands(int n);
    void analyse(const float* const* in, int nch, int n);
};

VoiceTone::VoiceTone() : impl(new Impl()) { prepare(48000.0, 512, 1); }
VoiceTone::~VoiceTone() { delete impl; }

void VoiceTone::prepare(double sampleRate, int maxBlockSize, int numChannels) {
    auto& m = *impl;
    m.fs = sampleRate > 0 ? sampleRate : 48000.0;
    m.maxBlock = std::max(16, maxBlockSize);
    m.channels = std::clamp(numChannels, 1, 2);
    for (int c = 0; c < 2; ++c) {
        m.dry[c].assign((size_t) m.maxBlock, 0.0);
        m.work[c].assign((size_t) m.maxBlock, 0.0);
        m.hp[c].assign((size_t) m.maxBlock, 0.0);
    }
    m.glideCoef = 1.0 - std::exp(-kSeg / (0.007 * m.fs));
    m.makeupCoef = 1.0 - std::exp(-1.0 / (0.005 * m.fs));
    m.wet.step = m.cutMix.step = 1.0 / (0.020 * m.fs);
    // analysis frame: ~21 ms (1024 at 48 kHz)
    m.N = 256;
    while (m.N < 0.02 * m.fs) m.N <<= 1;
    m.hop = m.N / 2;
    m.fft.init(m.N);
    m.ring.assign((size_t) m.N, 0.0);
    m.win.resize((size_t) m.N);
    for (int i = 0; i < m.N; ++i) m.win[(size_t) i] = 0.5 - 0.5 * std::cos(2.0 * tone::kPi * i / m.N);
    m.buf.assign((size_t) m.N, {});
    const int bins = m.N / 2 + 1;
    m.spec.assign((size_t) bins, 0.0);
    m.kw.assign((size_t) bins, 0.0);
    m.h2.assign((size_t) bins, 1.0);
    for (int b = 1; b < bins; ++b) {
        const double hz = b * m.fs / m.N;
        m.kw[(size_t) b] = hz <= 20000.0 ? tone::kWeight2(hz) : 0.0;
    }
    m.alpha = m.hop / (3.0 * m.fs);   // 3 s short-term average
    reset();
}

void VoiceTone::reset() {
    auto& m = *impl;
    for (auto& s : m.sec) s.st[0] = s.st[1] = {};
    for (auto& s : m.cut) s.st[0] = s.st[1] = {};
    std::fill(m.ring.begin(), m.ring.end(), 0.0);
    m.filled = m.sinceHop = 0;
    m.frames = 0.0;
    // before any speech: the LTASS shape stands in for the input spectrum
    for (size_t b = 1; b < m.spec.size(); ++b) m.spec[b] = std::pow(10.0, tone::ltassDb(b * m.fs / m.N) / 10.0);
    m.fresh = true;
    m.h2Dirty = true;
    m.segPos = 0;
    m.cutWarm = false;
}

void VoiceTone::setParams(const ToneParams& params) {
    ToneParams q = params;
    q.clamp();
    impl->box.write(q);
}

float VoiceTone::levelCorrectionDb() const { return (float) (20.0 * std::log10(impl->makeup)); }

// |H|^2 of the target settings per analysis bin (for the level correction)
void VoiceTone::Impl::designTargetsH2() {
    h2Dirty = false;
    if (p.isNeutral() || !p.autoLevel) {
        makeupTarget = 1.0;
        return;
    }
    Biquad q[ToneParams::kBands + 1];
    int nq = 0;
    for (int i = 1; i < ToneParams::kBands; ++i) {
        const auto& b = p.bands[(size_t) i];
        if (b.on && b.gainDb != 0.0f) q[nq++] = tone::design(ToneParams::kind(i), b.freqHz, b.gainDb, b.q, fs);
    }
    if (p.bands[0].on) {
        q[nq++] = tone::cookbook(ToneBandKind::LowCut, p.bands[0].freqHz, 0.0, p.lowCutSlope == 24 ? kQ24a : kQ12, fs);
        if (p.lowCutSlope == 24) q[nq++] = tone::cookbook(ToneBandKind::LowCut, p.bands[0].freqHz, 0.0, kQ24b, fs);
    }
    for (size_t b = 1; b < h2.size(); ++b) {
        double v = 1.0;
        if (kw[b] > 0.0)
            for (int i = 0; i < nq; ++i) v *= q[i].mag2(b * fs / N, fs);
        h2[b] = v;
    }
}

void VoiceTone::Impl::analyse(const float* const* in, int nch, int n) {
    const double scale = 1.0 / nch;
    for (int i = 0; i < n; ++i) {
        double x = 0.0;
        for (int c = 0; c < nch; ++c) x += in[c][i];
        ring[(size_t) filled] = x * scale;
        filled = (filled + 1) % N;
        if (++sinceHop < hop) continue;
        sinceHop = 0;
        double ms = 0.0;
        for (int k = 0; k < N; ++k) {
            const double v = ring[(size_t) ((filled + k) % N)];
            ms += v * v;
            buf[(size_t) k] = {v * win[(size_t) k], 0.0};
        }
        ms /= N;
        if (ms < 1e-7) continue;   // below -70 dBFS: not counted (BS.1770 absolute gate)
        fft.transform(buf.data());
        frames += 1.0;
        const double a = std::max(alpha, 1.0 / frames);   // plain mean for the first frames
        for (size_t b = 1; b < spec.size(); ++b) spec[b] += a * (std::norm(buf[b]) - spec[b]);
    }
}

// design the end-of-segment coefficients of shelf / bell `i` (after its glides moved one segment)
void VoiceTone::Impl::startSegment(int i) {
    sec[i].from = sec[i].to;
    lf[i].step(glideCoef);
    g[i].step(glideCoef);
    lq[i].step(glideCoef);
    sec[i].to = tone::design(ToneParams::kind(i), std::exp(lf[i].v), g[i].v, std::exp(lq[i].v), fs);
}

void VoiceTone::process(float* const* ch, int nch, int n) {
    auto& m = *impl;
    nch = std::clamp(nch, 1, m.channels);
    if (n <= 0) return;
    const int pos0 = m.segPos;   // where this block starts on the segment grid
    m.segPos = (pos0 + n) % kSeg;

    ToneParams np;
    if (m.box.read(np)) {
        const bool slopeChange = np.lowCutSlope != m.p.lowCutSlope;
        m.p = np;
        m.h2Dirty = true;
        for (int i = 1; i < ToneParams::kBands; ++i) {
            const auto& b = m.p.bands[(size_t) i];
            m.lf[i].t = std::log((double) b.freqHz);
            m.g[i].t = b.on ? (double) b.gainDb : 0.0;
            m.lq[i].t = std::log((double) b.q);
            if (m.fresh || !m.live[i]) {   // a band at rest takes the new place / width at once
                m.lf[i].v = m.lf[i].t;
                m.lq[i].v = m.lq[i].t;
            }
            if (m.fresh) m.g[i].v = m.g[i].t;
            m.g[i].eps = 1e-4;
        }
        m.cutLf.t = std::log((double) m.p.bands[0].freqHz);
        if (m.fresh || m.cutMix.v == 0.0) m.cutLf.v = m.cutLf.t;
        m.cutMix.on = m.p.bands[0].on && !slopeChange;
        if (slopeChange && m.cutMix.v == 0.0) m.cutSlope = m.p.lowCutSlope;
        m.wet.on = !m.p.bypass;
        if (m.fresh) {
            m.wet.v = m.wet.on ? 1.0 : 0.0;
            m.cutMix.v = m.cutMix.on ? 1.0 : 0.0;
            m.cutSlope = m.p.lowCutSlope;
        }
    }
    if (m.fresh) {
        m.fresh = false;
        for (int i = 1; i < ToneParams::kBands; ++i) {
            m.sec[i].to = tone::design(ToneParams::kind(i), std::exp(m.lf[i].v), m.g[i].v, std::exp(m.lq[i].v), m.fs);
            m.sec[i].from = m.sec[i].to;
        }
    }
    // the slope changes at the bottom of the low cut's fade
    if (m.cutSlope != m.p.lowCutSlope) {
        if (m.cutMix.v == 0.0) {
            m.cutSlope = m.p.lowCutSlope;
            for (auto& s : m.cut) s.st[0] = s.st[1] = {};
        }
        m.cutMix.on = m.cutSlope == m.p.lowCutSlope && m.p.bands[0].on;
    } else {
        m.cutMix.on = m.p.bands[0].on;
    }

    if (m.p.autoLevel) m.analyse(ch, nch, n);
    if (m.h2Dirty) m.designTargetsH2();
    if (m.p.autoLevel && !m.p.isNeutral()) {
        double num = 0.0, den = 0.0;
        for (size_t b = 1; b < m.spec.size(); ++b) {
            const double w = m.spec[b] * m.kw[b];
            num += w * m.h2[b];
            den += w;
        }
        const double gain = den > 0.0 && num > 0.0 ? std::sqrt(den / num) : 1.0;
        m.makeupTarget = std::clamp(gain, std::pow(10.0, -18.0 / 20.0), std::pow(10.0, 18.0 / 20.0));
    } else {
        m.makeupTarget = 1.0;
    }

    // ---- anything to do?
    bool anyLive = false;
    for (int i = 1; i < ToneParams::kBands; ++i) {
        const bool nl = m.g[i].v != 0.0 || m.g[i].moving();
        if (nl && !m.live[i]) {   // starts moving from rest: begin from its current place
            m.sec[i].to = tone::design(ToneParams::kind(i), std::exp(m.lf[i].v), m.g[i].v, std::exp(m.lq[i].v), m.fs);
            m.sec[i].from = m.sec[i].to;
        }
        m.live[i] = nl;
        anyLive = anyLive || nl;
    }
    const bool cutRuns = m.cutMix.v > 0.0 || m.cutMix.on;
    if (!anyLive && !cutRuns && m.makeup == 1.0 && m.makeupMid == 1.0 && m.makeupTarget == 1.0 && m.wet.idle()) {
        // pass-through: keep the band histories equal to the input (an identity filter's state)
        for (int c = 0; c < nch; ++c) {
            const double x1 = ch[c][n - 1], x2 = n > 1 ? (double) ch[c][n - 2] : m.sec[1].st[c].x1;
            for (int i = 1; i < ToneParams::kBands; ++i) m.sec[i].st[c] = {x1, x2, x1, x2};
        }
        return;
    }

    for (int c = 0; c < nch; ++c)
        for (int i = 0; i < n; ++i) m.dry[c][(size_t) i] = m.work[c][(size_t) i] = ch[c][i];

    // ---- low cut (crossfaded in / out)
    if (m.cutMix.v == 0.0) m.cutWarm = false;   // from rest: start from where it is now
    if (cutRuns) {
        const int nsec = m.cutSlope == 24 ? 2 : 1;
        const double qs[2] = {m.cutSlope == 24 ? kQ24a : kQ12, kQ24b};
        if (!m.cutWarm) {
            for (int s = 0; s < nsec; ++s)
                m.cut[s].from = m.cut[s].to = tone::cookbook(ToneBandKind::LowCut, std::exp(m.cutLf.v), 0.0, qs[s], m.fs);
            m.cutWarm = true;
        }
        Ramp mix[2] = {m.cutMix, m.cutMix};
        int pos = pos0;
        for (int i0 = 0; i0 < n;) {
            const int len = std::min(kSeg - pos, n - i0);
            if (pos == 0) {
                const bool moving = m.cutLf.moving();
                if (moving) m.cutLf.step(m.glideCoef);
                for (int s = 0; s < nsec; ++s) {
                    m.cut[s].from = m.cut[s].to;
                    if (moving) m.cut[s].to = tone::cookbook(ToneBandKind::LowCut, std::exp(m.cutLf.v), 0.0, qs[s], m.fs);
                }
            }
            for (int c = 0; c < nch; ++c) {
                double* w = m.work[c].data() + i0;
                for (int k = 0; k < len; ++k) {
                    const double t = (pos + k + 1.0) / kSeg;
                    double x = w[k];
                    const double xin = x;
                    for (int s = 0; s < nsec; ++s) {
                        const Biquad& A = m.cut[s].from;
                        const Biquad& B = m.cut[s].to;
                        const double b0 = A.b0 + (B.b0 - A.b0) * t, b1 = A.b1 + (B.b1 - A.b1) * t, b2 = A.b2 + (B.b2 - A.b2) * t;
                        const double a1 = A.a1 + (B.a1 - A.a1) * t, a2 = A.a2 + (B.a2 - A.a2) * t;
                        Df1& d = m.cut[s].st[c];
                        const double y = b0 * x + b1 * d.x1 + b2 * d.x2 - a1 * d.y1 - a2 * d.y2;
                        d.x2 = d.x1; d.x1 = x; d.y2 = d.y1; d.y1 = y;
                        x = y;
                    }
                    const double mv = mix[c].next();
                    w[k] = xin + (x - xin) * mv;
                }
            }
            i0 += len;
            pos = (pos + len) % kSeg;
        }
        m.cutMix = mix[0];
        if (m.cutMix.v == 0.0 && !m.cutMix.on) {
            for (auto& s : m.cut) s.st[0] = s.st[1] = {};
            m.cutWarm = false;
        }
    }

    // ---- shelves and bells
    for (int i = 1; i < ToneParams::kBands; ++i) {
        if (!m.live[i]) {   // identity: histories follow the input
            for (int c = 0; c < nch; ++c) {
                const auto& w = m.work[c];
                const double x1 = w[(size_t) n - 1], x2 = n > 1 ? w[(size_t) n - 2] : m.sec[i].st[c].x1;
                m.sec[i].st[c] = {x1, x2, x1, x2};
            }
            continue;
        }
        // the segment designs are shared by the channels: walk the segments once, channels inside
        for (int i0 = 0, pos = pos0; i0 < n;) {
            const int len = std::min(kSeg - pos, n - i0);
            if (pos == 0) {
                if (m.lf[i].moving() || m.g[i].moving() || m.lq[i].moving()) m.startSegment(i);
                else m.sec[i].from = m.sec[i].to;
            }
            const Biquad A = m.sec[i].from, B = m.sec[i].to;
            for (int c = 0; c < nch; ++c) {
                Df1& d = m.sec[i].st[c];
                double* w = m.work[c].data() + i0;
                for (int k = 0; k < len; ++k) {
                    const double t = (pos + k + 1.0) / kSeg;
                    const double b0 = A.b0 + (B.b0 - A.b0) * t, b1 = A.b1 + (B.b1 - A.b1) * t, b2 = A.b2 + (B.b2 - A.b2) * t;
                    const double a1 = A.a1 + (B.a1 - A.a1) * t, a2 = A.a2 + (B.a2 - A.a2) * t;
                    const double x = w[k];
                    const double y = b0 * x + b1 * d.x1 + b2 * d.x2 - a1 * d.y1 - a2 * d.y2;
                    d.x2 = d.x1; d.x1 = x; d.y2 = d.y1; d.y1 = y;
                    w[k] = y;
                }
            }
            i0 += len;
            pos = (pos + len) % kSeg;
        }
        if (m.g[i].v == 0.0 && !m.g[i].moving()) {   // came to rest at 0 dB: identity from here on
            for (int c = 0; c < nch; ++c) {
                auto& d = m.sec[i].st[c];
                d.y1 = d.x1;
                d.y2 = d.x2;
            }
        }
    }

    // ---- level correction and compare crossfade
    Ramp wet = m.wet;
    double mk = m.makeup, mid = m.makeupMid;
    for (int c = 0; c < nch; ++c) {
        wet = m.wet;
        mk = m.makeup;
        mid = m.makeupMid;
        for (int i = 0; i < n; ++i) {
            if (mk != m.makeupTarget || mid != m.makeupTarget) {   // second order: no corner when the target moves
                mid += (m.makeupTarget - mid) * m.makeupCoef;
                mk += (mid - mk) * m.makeupCoef;
                if (std::abs(m.makeupTarget - mid) < 1e-7 && std::abs(m.makeupTarget - mk) < 1e-7) mk = mid = m.makeupTarget;
            }
            const double wv = wet.next();
            const double y = m.work[c][(size_t) i] * mk;
            const double out = wv == 1.0 ? y : (wv == 0.0 ? m.dry[c][(size_t) i] : m.dry[c][(size_t) i] + (y - m.dry[c][(size_t) i]) * wv);
            ch[c][i] = (float) out;
        }
    }
    m.wet = wet;
    m.makeup = mk;
    m.makeupMid = mid;
}

}  // namespace singdsp
