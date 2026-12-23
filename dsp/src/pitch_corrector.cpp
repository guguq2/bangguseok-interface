// PitchCorrector - real-time monophonic pitch correction.
//
// Signal path (everything is driven sample by sample from a global sample counter, so the
// result does not depend on how the host splits the stream into blocks):
//
//   input ring ──► decimate (FIR, ~12 kHz) ──► YIN every hop (~2.7 ms) ──► full-rate refine
//        │                                                        │
//        │                                       target note / retune / humanize / flex / vibrato
//        │                                                        │ ratio, rho (formant / throat)
//        ├──► analysis pitch marks (one per period, aligned by correlation with the previous mark)
//        └──► TD-PSOLA synthesis: Hann grains (about two periods) taken around the nearest analysis
//             mark and overlap-added at synthesis marks spaced by period / ratio  ──► output (delay L)
//
// PSOLA re-spaces whole glottal periods instead of resampling them, so the spectral envelope
// (formants) stays where it was. Output pitch = 1 / synthesis spacing, so a hard-tuned note lands
// on the target even if the detector is a little off. Reading the grains at rate rho != 1 scales
// the envelope by rho: formant=false uses rho = ratio, throat t uses rho = 1/t.
//
// snap = false (voice changer): no target note; ratio = transpose only, and the synthesis spacing
// follows the local spacing of the analysis marks (interpolated at the middle of the output period,
// see SynthVoice::localPeriod) instead of the lagging detector period, so speech intonation passes
// through with no quantisation or lag. Same latency as snap = true.
#include "singdsp/singdsp.h"

#include "param_box.h"
#include "psola_engine.h"

#include <array>
#include <atomic>
#include <cmath>

namespace singdsp {

using detail::clampv;
using detail::kPi;

struct PitchCorrector::Impl {
    detail::Analyzer an;
    detail::SynthVoice sv;
    double mixStep = 0.0;

    // parameters
    detail::ParamBox<TuneParams> box;
    TuneParams p;
    std::array<bool, 12> allowed{};
    bool fresh = true;

    // control state
    double trend1 = 0.0, trend2 = 0.0;
    double corr = 0.0, vibCorr = 0.0, sustain = 0.0;
    int target = -1;
    double ratio = 1.0;
    double mix = 0.0;  // 0 = corrected, 1 = bypass

    // meter (written by the audio thread)
    std::atomic<bool> mVoiced{false};
    std::atomic<float> mHz{0.0f}, mCentsOff{0.0f}, mCorr{0.0f};
    std::atomic<int> mMidi{-1}, mTarget{-1};

    void prepare(double sampleRate) {
        an.prepare(sampleRate, p.voice);
        an.tracking = p.tracking;
        sv.prepare(an.in.size());
        mixStep = 1.0 / (0.010 * an.fs);
        updateAllowed();
        reset();
    }

    void updateAllowed() {
        TuneParams q = p;
        bool any = false;
        for (bool b : q.noteEnabled) any = any || b;
        if (!any) applyScale(q);  // all off -> derive from key + scale
        allowed = q.noteEnabled;
    }

    void reset() {
        an.reset();
        sv.reset(an);
        trend1 = trend2 = corr = vibCorr = sustain = 0.0;
        target = -1;
        ratio = std::pow(2.0, clampv(p.transpose, -12, 12) / 12.0);
        fresh = true;
        mVoiced.store(false, std::memory_order_relaxed);
        mHz.store(0.0f, std::memory_order_relaxed);
        mCentsOff.store(0.0f, std::memory_order_relaxed);
        mCorr.store(0.0f, std::memory_order_relaxed);
        mMidi.store(-1, std::memory_order_relaxed);
        mTarget.store(-1, std::memory_order_relaxed);
    }

    int nearestAllowed(double cents) const {
        const int m0 = static_cast<int>(std::lround(cents / 100.0));
        int best = -1;
        double bd = 1e9;
        for (int k = -12; k <= 12; ++k) {
            const int m = m0 + k;
            if (m < 0 || m > 140) continue;
            if (!allowed[static_cast<size_t>(m % 12)]) continue;
            const double d = std::abs(cents - 100.0 * m);
            if (d < bd) {
                bd = d;
                best = m;
            }
        }
        return best;
    }

    // Once per detector hop.
    void control(bool vNow, double fNow) {
        const double dt = an.hopSeconds();
        const bool was = an.updateVoicing(vNow, fNow);
        const double trCents = 100.0 * clampv(p.transpose, -12, 12);
        const double retune = clampv(static_cast<double>(p.retuneSpeed), 0.0, 400.0);
        if (an.voiced) {
            const double detune = clampv(static_cast<double>(p.detuneHz), 380.0, 500.0);
            const double pc = 6900.0 + 1200.0 * std::log2(an.f0 / detune);
            if (!p.snap) {
                // Voice changer: the melody / speech intonation passes untouched (PSOLA keeps every
                // detected period, so the output follows the input pitch with no quantisation),
                // only transpose (and formant / throat through rho) apply. The trend filter is kept
                // on the input so switching snap back on starts from the current pitch.
                trend1 = trend2 = pc;
                sustain = 0.0;
                target = -1;
                corr = vibCorr = 0.0;
                ratio = std::pow(2.0, trCents / 1200.0);
                mVoiced.store(true, std::memory_order_relaxed);
                mHz.store(static_cast<float>(an.f0), std::memory_order_relaxed);
                mMidi.store(static_cast<int>(std::lround(pc / 100.0)), std::memory_order_relaxed);
                mTarget.store(-1, std::memory_order_relaxed);
                mCentsOff.store(0.0f, std::memory_order_relaxed);
                mCorr.store(0.0f, std::memory_order_relaxed);
                return;
            }
            if (!was) {
                trend1 = trend2 = pc;
                sustain = 0.0;
                target = -1;
            }
            // Slow trend (2nd-order low-pass at 2 Hz) vs. vibrato (what is left).
            const double a = 1.0 - std::exp(-2.0 * kPi * 2.0 * dt);
            trend1 += a * (pc - trend1);
            trend2 += a * (trend1 - trend2);
            const double vib = clampv(pc - trend2, -150.0, 150.0);
            const double sv_ = 1.0 + clampv(static_cast<double>(p.naturalVibrato), -12.0, 12.0) / 12.0;
            const double pv = pc + (sv_ - 1.0) * vib;

            int newT = nearestAllowed(pv);
            if (target >= 0 && newT >= 0 && newT != target && allowed[static_cast<size_t>(target % 12)] &&
                std::abs(pv - 100.0 * target) <= std::abs(pv - 100.0 * newT) + 12.0)
                newT = target;  // 12-cent hysteresis against flipping between neighbours
            if (newT != target) sustain = 0.0;
            else sustain += dt;
            target = newT;

            double d = target >= 0 ? 100.0 * target - pv : 0.0;
            const double flex = clampv(static_cast<double>(p.flexTune), 0.0, 100.0);
            if (flex > 0.0) {
                const double window = 50.0 * (1.0 - flex / 100.0) + 2.0;
                d *= clampv((window + 8.0 - std::abs(d)) / 8.0, 0.0, 1.0);
            }
            const double hum = clampv(static_cast<double>(p.humanize), 0.0, 100.0);
            const double rt = retune + hum / 100.0 * 250.0 * clampv((sustain - 0.12) / 0.3, 0.0, 1.0);
            if (rt <= 0.5) corr = d;
            else corr += (d - corr) * (1.0 - std::exp(-dt / (rt / 3000.0)));
            vibCorr = (sv_ - 1.0) * vib;
            ratio = std::pow(2.0, (vibCorr + corr + trCents) / 1200.0);

            mVoiced.store(true, std::memory_order_relaxed);
            mHz.store(static_cast<float>(an.f0), std::memory_order_relaxed);
            mMidi.store(static_cast<int>(std::lround(pc / 100.0)), std::memory_order_relaxed);
            mTarget.store(target, std::memory_order_relaxed);
            mCentsOff.store(target >= 0 ? static_cast<float>(clampv(pc - 100.0 * target, -100.0, 100.0)) : 0.0f,
                            std::memory_order_relaxed);
            mCorr.store(static_cast<float>(vibCorr + corr), std::memory_order_relaxed);
        } else {
            corr *= std::exp(-dt / 0.03);
            if (std::abs(corr) < 1e-6) corr = 0.0;
            vibCorr = 0.0;
            target = -1;
            ratio = std::pow(2.0, trCents / 1200.0);
            mVoiced.store(false, std::memory_order_relaxed);
            mHz.store(0.0f, std::memory_order_relaxed);
            mMidi.store(-1, std::memory_order_relaxed);
            mTarget.store(-1, std::memory_order_relaxed);
            mCentsOff.store(0.0f, std::memory_order_relaxed);
            mCorr.store(0.0f, std::memory_order_relaxed);
        }
    }

    // Grain read rate: 1 keeps formants; ratio moves them with the pitch; 1/throat lengthens the tract.
    double rho() const {
        const double throat = clampv(static_cast<double>(p.throat), 0.5, 2.0);
        const double base = p.formant ? 1.0 : ratio;
        return base / throat;
    }

    void process(float* mono, int numSamples) {
        TuneParams np;
        if (box.read(np)) {
            const bool voiceChanged = np.voice != p.voice;
            p = np;
            if (voiceChanged) an.configureVoice(p.voice);
            an.tracking = p.tracking;
            updateAllowed();
        }
        const double mixTarget = p.bypass ? 1.0 : 0.0;
        if (fresh) {
            mix = mixTarget;
            fresh = false;
            if (!an.voiced) ratio = std::pow(2.0, clampv(p.transpose, -12, 12) / 12.0);
        }
        for (int i = 0; i < numSamples; ++i) {
            bool vNow = false;
            double f = 0.0;
            if (an.push(mono[i], vNow, f)) control(vNow, f);
            an.placeMarks();
            sv.run(an, ratio, rho(), !p.snap);

            const double wet = sv.emit(an);
            const int64_t o = an.n - an.L;
            const double dry = o >= 0 ? static_cast<double>(an.x(o)) : 0.0;
            if (mix != mixTarget)
                mix = mixTarget > mix ? std::min(mixTarget, mix + mixStep) : std::max(mixTarget, mix - mixStep);
            const double y = mix >= 1.0 ? dry : mix <= 0.0 ? wet : mix * dry + (1.0 - mix) * wet;
            mono[i] = static_cast<float>(y);
            ++an.n;
        }
    }
};

PitchCorrector::PitchCorrector() : impl(new Impl) { impl->prepare(48000.0); }
PitchCorrector::~PitchCorrector() { delete impl; }

void PitchCorrector::prepare(double sampleRate, int /*maxBlockSize*/) { impl->prepare(sampleRate); }
void PitchCorrector::reset() { impl->reset(); }
void PitchCorrector::setParams(const TuneParams& params) { impl->box.write(params); }
void PitchCorrector::process(float* mono, int numSamples) {
    if (mono != nullptr && numSamples > 0) impl->process(mono, numSamples);
}

TuneMeter PitchCorrector::meter() const {
    TuneMeter m;
    m.voiced = impl->mVoiced.load(std::memory_order_relaxed);
    m.detectedHz = impl->mHz.load(std::memory_order_relaxed);
    m.detectedMidi = impl->mMidi.load(std::memory_order_relaxed);
    m.targetMidi = impl->mTarget.load(std::memory_order_relaxed);
    m.centsOff = impl->mCentsOff.load(std::memory_order_relaxed);
    m.correctionCents = impl->mCorr.load(std::memory_order_relaxed);
    return m;
}

int PitchCorrector::latencySamples() const { return impl->an.L; }

}  // namespace singdsp
