// NoiseGate - peak-detector gate with hysteresis, hold, and click-free gain smoothing.
// Gain moves through two cascaded one-pole smoothers in the linear domain, so the gain curve
// starts and ends with zero slope (no step = no click), for opening and closing alike.
#include "singdsp/singdsp.h"

#include "param_box.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace singdsp {

struct NoiseGate::Impl {
    double fs = 48000.0;
    detail::ParamBox<GateParams> box;
    GateParams p;
    bool fresh = true;  // first process() after prepare/reset: snap the bypass mix

    // derived
    double detRelease = 0.0, attCoef = 0.0, relCoef = 0.0, thrLin = 0.0, closeLin = 0.0, rangeLin = 0.0;
    int holdSamples = 0;
    double mixStep = 0.0;

    // state
    double env = 0.0, g1 = 0.0, g2 = 0.0, mix = 0.0;
    int holdLeft = 0;
    bool open = false;
    std::atomic<float> grDb{0.0f};

    static double onePole(double samples) { return samples <= 1.0 ? 1.0 : 1.0 - std::exp(-1.0 / samples); }

    void derive() {
        const double thr = std::clamp(static_cast<double>(p.thresholdDb), -120.0, 0.0);
        thrLin = std::pow(10.0, thr / 20.0);
        closeLin = std::pow(10.0, (thr - 3.0) / 20.0);  // 3 dB hysteresis
        rangeLin = std::pow(10.0, std::clamp(static_cast<double>(p.rangeDb), -120.0, 0.0) / 20.0);
        const double att = std::clamp(static_cast<double>(p.attackMs), 0.1, 500.0);
        const double rel = std::clamp(static_cast<double>(p.releaseMs), 1.0, 5000.0);
        attCoef = onePole(att * 1e-3 * fs / 4.0);
        relCoef = onePole(rel * 1e-3 * fs / 6.0);
        holdSamples = static_cast<int>(std::clamp(static_cast<double>(p.holdMs), 0.0, 5000.0) * 1e-3 * fs);
        detRelease = std::exp(-1.0 / (0.020 * fs));
    }

    void resetState() {
        env = 0.0;
        g1 = g2 = rangeLin;  // start closed
        holdLeft = 0;
        open = false;
        fresh = true;
        grDb.store(static_cast<float>(20.0 * std::log10(std::max(g2, 1e-9))), std::memory_order_relaxed);
    }
};

NoiseGate::NoiseGate() : impl(new Impl) {
    impl->derive();
    impl->resetState();
}
NoiseGate::~NoiseGate() { delete impl; }

void NoiseGate::prepare(double sampleRate, int /*maxBlockSize*/) {
    impl->fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
    impl->mixStep = 1.0 / (0.005 * impl->fs);
    impl->derive();
    impl->resetState();
}

void NoiseGate::reset() { impl->resetState(); }

void NoiseGate::setParams(const GateParams& params) { impl->box.write(params); }

void NoiseGate::process(float* mono, int numSamples) {
    Impl& s = *impl;
    if (s.box.read(s.p)) s.derive();
    const double mixTarget = s.p.bypass ? 1.0 : 0.0;
    if (s.fresh) {
        s.mix = mixTarget;
        s.fresh = false;
    }
    for (int i = 0; i < numSamples; ++i) {
        double x = mono[i];
        if (!std::isfinite(x)) x = 0.0;
        const double ax = std::abs(x);
        s.env = ax > s.env ? ax : s.env * s.detRelease;
        if (s.env >= s.thrLin) {
            s.open = true;
            s.holdLeft = s.holdSamples;
        } else if (s.env < s.closeLin) {
            if (s.holdLeft > 0) --s.holdLeft;
            else s.open = false;
        }
        const double target = s.open ? 1.0 : s.rangeLin;
        const double c = target > s.g1 ? s.attCoef : s.relCoef;
        s.g1 += (target - s.g1) * c;
        s.g2 += (s.g1 - s.g2) * c;
        const double wet = x * s.g2;
        if (s.mix != mixTarget) {
            s.mix = mixTarget > s.mix ? std::min(mixTarget, s.mix + s.mixStep) : std::max(mixTarget, s.mix - s.mixStep);
        }
        mono[i] = static_cast<float>(s.mix >= 1.0 ? x : s.mix <= 0.0 ? wet : s.mix * x + (1.0 - s.mix) * wet);
    }
    s.grDb.store(static_cast<float>(20.0 * std::log10(std::max(s.g2, 1e-9))), std::memory_order_relaxed);
}

float NoiseGate::gainReductionDb() const { return std::min(0.0f, impl->grDb.load(std::memory_order_relaxed)); }

}  // namespace singdsp
