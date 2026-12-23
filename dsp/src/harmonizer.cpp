// Harmonizer - up to two scale-aware harmony voices that follow the singer.
//
// One Analyzer (detection, voicing, pitch marks) is shared by both voices; each voice is its own
// PSOLA SynthVoice with its own ratio. The lead pitch is quantised to the nearest scale note (with
// hysteresis), the harmony note is that note +degrees scale steps (semitones in Chromatic), and the
// lead's deviation from its note is pulled away with retuneSpeed so the voices sit on scale notes.
// HarmonyParams::transpose (= TuneParams::transpose) then shifts every voice by the same semitones as
// the corrected lead, keeping the scale-step interval to it; the key/scale stay the original ones.
//
// Per voice after synthesis: fade envelope (voiced && enabled, two-pole, no clicks) -> level ->
// per-voice delay (delayMs, slewed when changed) -> balance pan. The output is delayed by exactly the
// PitchCorrector latency (same Analyzer configuration), plus delayMs on purpose.
#include "singdsp/singdsp.h"

#include "param_box.h"
#include "psola_engine.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace singdsp {

using detail::clampv;

struct Harmonizer::Impl {
    static constexpr int kVoices = 2;

    detail::Analyzer an;
    detail::SynthVoice sv[kVoices];
    detail::ParamBox<HarmonyParams> box;
    HarmonyParams p;
    bool fresh = true;

    // scale
    int scaleNotes[12] = {};
    int scaleCount = 12;
    bool chromatic = false;

    // lead tracking
    int leadNote = -1;
    double corr = 0.0;
    double ratio[kVoices] = {1.0, 1.0};

    // output stage
    std::vector<uint8_t> voicedHist;
    int voicedLag = 0;  // how far behind the input the voicing flag is read (matches the output time)
    double envCoef = 0.0, smoothCoef = 0.0;
    struct Out {
        double g1 = 0.0, g2 = 0.0;      // fade envelope
        double lvl = 0.0, pl = 0.0, pr = 0.0;
        std::vector<float> dl;
        int64_t dmask = 0;
        double delay = 0.0;             // current delay in samples (slews to the target)
    } out[kVoices];

    void prepare(double sampleRate) {
        an.prepare(sampleRate, p.voice);
        an.tracking = p.tracking;
        for (auto& v : sv) v.prepare(an.in.size());
        voicedHist.assign(an.in.size(), 0);
        voicedLag = an.L - static_cast<int>(std::lround(0.008 * an.fs));
        envCoef = 1.0 - std::exp(-1.0 / (0.004 * an.fs));
        smoothCoef = 1.0 - std::exp(-1.0 / (0.010 * an.fs));
        const size_t dsize = detail::nextPow2(static_cast<size_t>(0.032 * an.fs) + 8);
        for (auto& o : out) {
            o.dl.assign(dsize, 0.0f);
            o.dmask = static_cast<int64_t>(dsize) - 1;
        }
        updateScale();
        reset();
    }

    void reset() {
        an.reset();
        for (auto& v : sv) v.reset(an);
        std::fill(voicedHist.begin(), voicedHist.end(), uint8_t{0});
        leadNote = -1;
        corr = 0.0;
        for (int i = 0; i < kVoices; ++i) {
            ratio[i] = 1.0;
            Out& o = out[i];
            o.g1 = o.g2 = 0.0;
            std::fill(o.dl.begin(), o.dl.end(), 0.0f);
        }
        fresh = true;
    }

    void updateScale() {
        TuneParams t;
        t.key = p.key;
        t.scale = p.scale;
        applyScale(t);
        chromatic = p.scale == Scale::Chromatic;
        scaleCount = 0;
        for (int pc = 0; pc < 12; ++pc)
            if (t.noteEnabled[static_cast<size_t>(pc)]) scaleNotes[scaleCount++] = pc;
    }

    bool inScale(int m) const {
        const int pc = ((m % 12) + 12) % 12;
        for (int k = 0; k < scaleCount; ++k)
            if (scaleNotes[k] == pc) return true;
        return false;
    }

    int nearestScaleNote(double cents) const {
        const int m0 = static_cast<int>(std::lround(cents / 100.0));
        int best = -1;
        double bd = 1e9;
        for (int k = -12; k <= 12; ++k) {
            const int m = m0 + k;
            if (m < 0 || m > 140 || !inScale(m)) continue;
            const double d = std::abs(cents - 100.0 * m);
            if (d < bd) bd = d, best = m;
        }
        return best;
    }

    // Note `degrees` scale steps away from the in-scale note m (semitones in Chromatic).
    int stepNote(int m, int degrees) const {
        if (chromatic || scaleCount == 12) return m + degrees;
        const int pc = m % 12;
        int idx = 0;
        while (idx < scaleCount && scaleNotes[idx] != pc) ++idx;
        if (idx == scaleCount) return m + degrees;  // not in scale (cannot happen after quantising)
        const int total = (m / 12) * scaleCount + idx + degrees;
        const int oct = total >= 0 ? total / scaleCount : -((-total + scaleCount - 1) / scaleCount);
        return oct * 12 + scaleNotes[total - oct * scaleCount];
    }

    void control(bool vNow, double fNow) {
        const double dt = an.hopSeconds();
        const bool was = an.updateVoicing(vNow, fNow);
        if (!an.voiced) return;  // keep the last ratios; the fade envelope closes the output
        const double detune = clampv(static_cast<double>(p.detuneHz), 380.0, 500.0);
        const double pc = 6900.0 + 1200.0 * std::log2(an.f0 / detune);
        if (!was) {
            leadNote = -1;
            corr = 0.0;
        }
        int m = nearestScaleNote(pc);
        if (m < 0) return;
        if (leadNote >= 0 && m != leadNote && inScale(leadNote) &&
            std::abs(pc - 100.0 * leadNote) <= std::abs(pc - 100.0 * m) + 12.0)
            m = leadNote;  // hysteresis
        leadNote = m;
        const double dev = pc - 100.0 * m;
        const double rt = clampv(static_cast<double>(p.retuneSpeed), 0.0, 400.0);
        if (rt <= 0.5) corr = -dev;
        else corr += (-dev - corr) * (1.0 - std::exp(-dt / (rt / 3000.0)));
        const double det = clampv(static_cast<double>(p.detuneCents), 0.0, 50.0);
        // The corrected lead is "scale note m, then transpose semitones"; the harmony is "scale note
        // hm (found in the original key), then the same transpose", so the interval to the lead stays.
        const int tr = clampv(p.transpose, -12, 12);
        for (int i = 0; i < kVoices; ++i) {
            const int deg = clampv(p.voices[static_cast<size_t>(i)].degrees, -24, 24);
            const int hm = stepNote(m, deg);
            const double cents = clampv(100.0 * (hm - m + tr) + corr + (i == 0 ? det : -det), -2400.0, 2400.0);
            ratio[i] = std::pow(2.0, cents / 1200.0);
        }
    }

    double targetLevel(int i) const {
        return std::pow(10.0, clampv(static_cast<double>(p.voices[static_cast<size_t>(i)].levelDb), -60.0, 12.0) / 20.0);
    }
    void targetPan(int i, double& l, double& r) const {
        const double pan = clampv(static_cast<double>(p.voices[static_cast<size_t>(i)].pan), -1.0, 1.0);
        l = pan <= 0.0 ? 1.0 : 1.0 - pan;  // balance law: centre = unity on both sides
        r = pan >= 0.0 ? 1.0 : 1.0 + pan;
    }
    double targetDelay() const { return std::round(clampv(static_cast<double>(p.delayMs), 0.0, 30.0) * 1e-3 * an.fs); }

    void process(const float* in, float* outL, float* outR, int numSamples) {
        HarmonyParams np;
        if (box.read(np)) {
            const bool voiceChanged = np.voice != p.voice;
            p = np;
            if (voiceChanged) an.configureVoice(p.voice);
            an.tracking = p.tracking;
            updateScale();
        }
        if (fresh) {
            for (int i = 0; i < kVoices; ++i) {
                Out& o = out[i];
                o.lvl = targetLevel(i);
                targetPan(i, o.pl, o.pr);
                o.delay = targetDelay();
            }
            fresh = false;
        }
        double tl[kVoices], tpl[kVoices], tpr[kVoices], rho[kVoices];
        bool on[kVoices];
        for (int i = 0; i < kVoices; ++i) {
            tl[i] = targetLevel(i);
            targetPan(i, tpl[i], tpr[i]);
            on[i] = p.enabled && p.voices[static_cast<size_t>(i)].enabled;
        }
        const double tDelay = targetDelay();

        for (int s = 0; s < numSamples; ++s) {
            const float xin = in[s];  // read before writing (in may alias an output)
            bool vNow = false;
            double f = 0.0;
            if (an.push(xin, vNow, f)) control(vNow, f);
            voicedHist[static_cast<size_t>(an.n & an.mask)] = an.voiced ? 1 : 0;
            an.placeMarks();
            const int64_t vIdx = an.n - voicedLag;
            const bool voicedOut = vIdx >= 0 && voicedHist[static_cast<size_t>(vIdx & an.mask)] != 0;

            double l = 0.0, r = 0.0;
            for (int i = 0; i < kVoices; ++i) {
                rho[i] = p.formant ? 1.0 : ratio[i];
                sv[i].run(an, ratio[i], rho[i]);
                const double wet = sv[i].emit(an);
                Out& o = out[i];
                const double target = on[i] && voicedOut ? 1.0 : 0.0;
                o.g1 += (target - o.g1) * envCoef;
                o.g2 += (o.g1 - o.g2) * envCoef;
                if (target == 0.0 && o.g2 < 1e-7) o.g1 = o.g2 = 0.0;
                o.lvl += (tl[i] - o.lvl) * smoothCoef;
                o.pl += (tpl[i] - o.pl) * smoothCoef;
                o.pr += (tpr[i] - o.pr) * smoothCoef;
                const double y = o.g2 == 0.0 ? 0.0 : wet * o.g2 * o.lvl;

                // per-voice delay line (linear interpolation, slews 1/8 sample per sample on change)
                const int64_t w = an.n;
                o.dl[static_cast<size_t>(w & o.dmask)] = static_cast<float>(y);
                if (o.delay != tDelay) o.delay = tDelay > o.delay ? std::min(tDelay, o.delay + 0.125) : std::max(tDelay, o.delay - 0.125);
                const double rp = static_cast<double>(w) - o.delay;
                const double fl = std::floor(rp);
                const double fr = rp - fl;
                const int64_t ri = static_cast<int64_t>(fl);
                const double a = ri >= 0 ? o.dl[static_cast<size_t>(ri & o.dmask)] : 0.0;
                const double b = ri + 1 >= 0 ? o.dl[static_cast<size_t>((ri + 1) & o.dmask)] : 0.0;
                const double d = fr == 0.0 ? a : a + (b - a) * fr;
                l += d * o.pl;
                r += d * o.pr;
            }
            outL[s] = static_cast<float>(l);
            outR[s] = static_cast<float>(r);
            ++an.n;
        }
    }
};

Harmonizer::Harmonizer() : impl(new Impl) { impl->prepare(48000.0); }
Harmonizer::~Harmonizer() { delete impl; }
void Harmonizer::prepare(double sampleRate, int /*maxBlockSize*/) { impl->prepare(sampleRate); }
void Harmonizer::reset() { impl->reset(); }
void Harmonizer::setParams(const HarmonyParams& params) { impl->box.write(params); }
void Harmonizer::process(const float* monoIn, float* outLeft, float* outRight, int numSamples) {
    if (monoIn == nullptr || outLeft == nullptr || outRight == nullptr || numSamples <= 0) return;
    impl->process(monoIn, outLeft, outRight, numSamples);
}
int Harmonizer::latencySamples() const { return impl->an.L; }

}  // namespace singdsp
