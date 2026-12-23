// VoiceColor - character effects for the voice changer, on the mono voice after PitchCorrector.
//
//   [tone group: low cut (4th-order Butterworth high-pass) -> drive (soft tanh, 1st-order
//   antiderivative anti-aliasing) -> ring modulator (sine carrier) -> high cut (4th-order Butterworth
//   low-pass) -> level matching to the RMS entering the group] -> tremolo -> single feedback echo
//   (<= 500 ms, buffer allocated in prepare) -> output gain -> soft knee 0.9..0.98 (tone group only)
//
// The level matching makes the group's loudness independent of how loud the user speaks and of the
// shape of their voice spectrum; outGainDb is left for small taste trims.
//
// Everything runs sample by sample. Continuous values glide (one-pole, ~20 ms; cut-offs and the
// ring frequency in the log domain); switching a stage on or off fades it in or out over 10 ms with
// a linear ramp, so the ramp reaches exactly 0 and an idle stage is skipped. With every stage idle,
// unity gain and no bypass fade running, the output is the input bit for bit; bypass (the default)
// returns before touching the buffer. Adds no latency (the drive's anti-aliasing averages over the
// last two samples, half a sample of group delay while drive is on).
#include "singdsp/singdsp.h"

#include "param_box.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace singdsp {

namespace {

constexpr double kPi = 3.14159265358979323846;

double finiteOr(float v, double fallback) { return std::isfinite(v) ? static_cast<double>(v) : fallback; }

// log(cosh(u)) without overflow.
double logCosh(double u) {
    const double a = std::abs(u);
    return a + std::log1p(std::exp(-2.0 * a)) - 0.6931471805599453;
}

// One-pole glide toward a target; snaps when close so it settles exactly.
struct Glide {
    double v = 0.0, target = 0.0, coef = 1.0, eps = 1e-6;
    void jump(double t) { v = target = t; }
    double next() {
        if (v != target) {
            v += (target - v) * coef;
            if (std::abs(target - v) <= eps) v = target;
        }
        return v;
    }
};

// Linear 0..1 ramp that reaches its ends exactly.
struct Ramp {
    double v = 0.0, step = 0.0;
    bool on = false;
    double next() {
        if (on && v < 1.0) v = std::min(1.0, v + step);
        else if (!on && v > 0.0) v = std::max(0.0, v - step);
        return v;
    }
    bool idle() const { return !on && v == 0.0; }
};

// Topology-preserving state-variable filter section (Simper), 2nd order.
struct Svf {
    double ic1 = 0.0, ic2 = 0.0;
    void reset() { ic1 = ic2 = 0.0; }
    // returns low-pass and high-pass outputs
    void run(double x, double a1, double a2, double a3, double k, double& lp, double& hp) {
        const double v3 = x - ic2;
        const double v1 = a1 * ic1 + a2 * v3;
        const double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;
        lp = v2;
        hp = x - k * v1 - v2;
    }
};

// 4th-order Butterworth = two SVF sections with Q = 0.5412 and 1.3066.
struct Butter4 {
    Svf s[2];
    double a[2][3] = {};
    double k[2] = {1.0 / 0.5411961001461970, 1.0 / 1.3065629648763766};
    double lastHz = -1.0;
    void reset() { s[0].reset(), s[1].reset(); }
    void tune(double hz, double fs) {
        if (hz == lastHz) return;
        lastHz = hz;
        const double g = std::tan(kPi * std::clamp(hz, 10.0, 0.45 * fs) / fs);
        for (int i = 0; i < 2; ++i) {
            const double a1 = 1.0 / (1.0 + g * (g + k[i]));
            a[i][0] = a1;
            a[i][1] = g * a1;
            a[i][2] = g * a[i][1];
        }
    }
    double run(double x, bool highPass) {
        double lp, hp;
        for (int i = 0; i < 2; ++i) {
            s[i].run(x, a[i][0], a[i][1], a[i][2], k[i], lp, hp);
            x = highPass ? hp : lp;
        }
        return x;
    }
};

}  // namespace

struct VoiceColor::Impl {
    double fs = 48000.0;
    detail::ParamBox<ColorParams> box;
    ColorParams p;
    bool fresh = true;

    Ramp bypass;  // v = 1: dry
    // drive
    Glide drive;
    double dPrev = 0.0;  // previous input sample of the drive stage
    // tone group (low cut -> drive -> ring -> high cut) level matching: 2-pole mean-square envelopes
    // of what enters and what leaves the group, peak envelopes for the peak cap
    double envCoef = 0.0, eIn1 = 0.0, eIn2 = 0.0, eOut1 = 0.0, eOut2 = 0.0;
    double pkRel = 0.0, pkIn = 0.0, pkOut = 0.0;
    double comp = 1.0, compDown = 0.0, compUp = 0.0;  // applied correction, falls fast / rises slowly
    bool compFresh = true;                            // group (re)started: comp not measured yet
    double ffDrive = 0.0, ffGain = 1.0;               // drive value / small-signal gain last seen
    int64_t guard = 0, guardLen = 0;                  // samples left of the transition guard
    // ring
    Ramp ringOn;
    Glide ringLogHz, ringMix;
    double ringPhase = 0.0;
    // filters
    Ramp lowOn, highOn;
    Glide lowLogHz, highLogHz;
    Butter4 low, high;
    // tremolo
    Ramp tremOn;
    Glide tremHz, tremDepth;
    double tremPhase = 0.0;
    // echo
    Ramp echoOn;
    Glide echoDelay, echoFb, echoMix;  // delay in samples
    std::vector<float> echoBuf;
    int64_t echoMask = 0, echoW = 0, echoFlush = 0;
    // output
    Glide gain;

    void prepare(double sampleRate) {
        fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
        size_t n = 1;
        while (n < static_cast<size_t>(0.5 * fs) + 8) n <<= 1;
        echoBuf.assign(n, 0.0f);
        echoMask = static_cast<int64_t>(n) - 1;
        const double step = 1.0 / (0.010 * fs);
        for (Ramp* r : {&bypass, &ringOn, &lowOn, &highOn, &tremOn, &echoOn}) r->step = step;
        const double c20 = 1.0 - std::exp(-1.0 / (0.020 * fs));
        for (Glide* g : {&drive, &ringLogHz, &ringMix, &lowLogHz, &highLogHz, &tremHz, &tremDepth, &echoFb, &echoMix, &gain})
            g->coef = c20;
        echoDelay.coef = 1.0 - std::exp(-1.0 / (0.050 * fs));
        envCoef = 1.0 - std::exp(-1.0 / (0.015 * fs));
        pkRel = std::exp(-1.0 / (0.150 * fs));
        compDown = 1.0 - std::exp(-1.0 / (0.0005 * fs));
        compUp = 1.0 - std::exp(-1.0 / (0.030 * fs));
        guardLen = static_cast<int64_t>(0.060 * fs);
        echoDelay.eps = 1e-4;
        ringLogHz.eps = lowLogHz.eps = highLogHz.eps = 1e-6;
        reset();
    }

    void clearEnv() {
        eIn1 = eIn2 = eOut1 = eOut2 = 0.0;
        pkIn = pkOut = 0.0;
        compFresh = true;
        guard = 0;
    }

    // Small-signal gain of the drive curve (slope at 0): the starting correction when the group
    // starts, so the first note does not come out with the drive's full boost before the envelopes
    // have measured it.
    static double driveSmallGain(double d) {
        const double g = 1.0 + 15.0 * d;
        return (1.0 - d) + d * g / std::tanh(g);
    }

    // A tone-group parameter is still moving (a stage fading in or out, a cut-off, ring or drive
    // value gliding): the level entering the group changes faster than the envelopes follow.
    static bool moving(const Ramp& r) { return r.on ? r.v < 1.0 : r.v > 0.0; }
    bool groupMoving() const {
        return moving(lowOn) || moving(highOn) || moving(ringOn) || drive.v != drive.target ||
               (lowOn.v > 0.0 && lowLogHz.v != lowLogHz.target) || (highOn.v > 0.0 && highLogHz.v != highLogHz.target) ||
               (ringOn.v > 0.0 && (ringLogHz.v != ringLogHz.target || ringMix.v != ringMix.target));
    }

    // Level-matching bounds of the tone group. Down to -30 dB: drive 1 adds up to +24 dB to quiet
    // input. Up to +15 dB: the narrowest band preset (megaphone 700-4500 Hz) on a low male vowel with
    // little energy above 700 Hz loses about 13 dB; more than that would only lift hiss and hum
    // when the band holds next to nothing of the voice.
    static constexpr double kCompMin = 0.031622776601683794, kCompMax = 5.623413251903491;
    // envelope floor (-120 dBFS): silence gives a ratio of 1, never a division by zero
    static constexpr double kFloor = 1e-12;

    // Soft knee at the very end (tone group only): unchanged up to 0.9, then bends toward 0.97.
    static double knee(double y) {
        const double a = std::abs(y);
        if (a <= 0.9) return y;
        const double k = 0.9 + 0.07 * std::tanh((a - 0.9) / 0.07);
        return y < 0.0 ? -k : k;
    }

    void reset() {
        dPrev = 0.0;
        clearEnv();
        ringPhase = tremPhase = 0.0;
        low.reset();
        high.reset();
        std::fill(echoBuf.begin(), echoBuf.end(), 0.0f);
        echoW = 0;
        echoFlush = 0;
        fresh = true;
    }

    // Targets from the current parameters.
    void retarget(bool snap) {
        const bool byp = p.bypass;
        const double dr = std::clamp(finiteOr(p.drive, 0.0), 0.0, 1.0);
        const double rHz = std::clamp(finiteOr(p.ringHz, 0.0), 0.0, 0.45 * fs);
        const double rMix = std::clamp(finiteOr(p.ringMix, 1.0), 0.0, 1.0);
        const double lc = std::clamp(finiteOr(p.lowCutHz, 0.0), 0.0, 0.45 * fs);
        const double hc = std::clamp(finiteOr(p.highCutHz, 0.0), 0.0, 0.45 * fs);
        const double tHz = std::clamp(finiteOr(p.tremoloHz, 0.0), 0.0, 50.0);
        const double tDep = std::clamp(finiteOr(p.tremoloDepth, 0.0), 0.0, 1.0);
        const double eMs = std::clamp(finiteOr(p.echoMs, 0.0), 0.0, 500.0);
        const double eFb = std::clamp(finiteOr(p.echoFeedback, 0.3), 0.0, 0.9);
        const double eMix = std::clamp(finiteOr(p.echoMix, 0.3), 0.0, 1.0);
        const double g = std::pow(10.0, std::clamp(finiteOr(p.outGainDb, 0.0), -40.0, 24.0) / 20.0);

        bypass.on = byp;
        drive.target = dr;
        // A stage that is switching on starts at its target value (no sweep from an old setting).
        auto turnOn = [&](Ramp& r, bool want, Glide& gl, double t) {
            if (want && r.v == 0.0) gl.jump(t);
            else if (want) gl.target = t;
            r.on = want;
        };
        turnOn(ringOn, rHz > 0.0, ringLogHz, rHz > 0.0 ? std::log2(rHz) : ringLogHz.v);
        ringMix.target = rMix;
        if (lc > 0.0 && lowOn.v == 0.0) low.reset();
        turnOn(lowOn, lc > 0.0, lowLogHz, lc > 0.0 ? std::log2(lc) : lowLogHz.v);
        if (hc > 0.0 && highOn.v == 0.0) high.reset();
        turnOn(highOn, hc > 0.0, highLogHz, hc > 0.0 ? std::log2(hc) : highLogHz.v);
        turnOn(tremOn, tHz > 0.0 && tDep > 0.0, tremHz, tHz > 0.0 ? tHz : tremHz.v);
        tremDepth.target = tDep;
        const double dSamples = std::max(1.0, eMs * 1e-3 * fs);
        turnOn(echoOn, eMs > 0.0, echoDelay, eMs > 0.0 ? dSamples : echoDelay.v);
        echoFb.target = eFb;
        echoMix.target = eMix;
        gain.target = g;

        if (snap) {  // first block after prepare/reset: start at the targets, no fades
            bypass.v = byp ? 1.0 : 0.0;
            drive.jump(dr);
            for (Ramp* r : {&ringOn, &lowOn, &highOn, &tremOn, &echoOn}) r->v = r->on ? 1.0 : 0.0;
            ringMix.jump(rMix);
            tremDepth.jump(tDep);
            echoFb.jump(eFb);
            echoMix.jump(eMix);
            gain.jump(g);
            if (ringOn.on) ringLogHz.jump(std::log2(rHz));
            if (lowOn.on) lowLogHz.jump(std::log2(lc));
            if (highOn.on) highLogHz.jump(std::log2(hc));
            if (tremOn.on) tremHz.jump(tHz);
            if (echoOn.on) echoDelay.jump(dSamples);
        }
    }

    double driveStage(double x) {
        const double d = drive.next();
        if (d == 0.0) {
            dPrev = x;
            return x;
        }
        const double g = 1.0 + 15.0 * d;  // up to +24 dB into the curve
        const double tg = std::tanh(g);
        const double x0 = dPrev;
        dPrev = x;
        double sat;
        const double dx = x - x0;
        if (std::abs(dx) < 1e-6) {
            sat = std::tanh(g * 0.5 * (x + x0)) / tg;
        } else {
            // 1st-order ADAA: mean of f over [x0, x], F(u) = logcosh(g u) / (g tanh g)
            sat = (logCosh(g * x) - logCosh(g * x0)) / (g * tg * dx);
        }
        return (1.0 - d) * x + d * sat;
    }

    void process(float* mono, int n) {
        ColorParams np;
        const bool got = box.read(np);
        if (got) p = np;
        if (got || fresh) retarget(fresh);
        fresh = false;
        if (bypass.on && bypass.v == 1.0) {
            dPrev = mono[n - 1];  // keep the drive history current for a clean switch-on
            clearEnv();
            return;
        }
        for (int i = 0; i < n; ++i) {
            const double dry = mono[i];
            double x = dry;

            // low cut before the drive: saturating a band-limited voice keeps the peaks bounded (a
            // high-pass after the curve turns the flattened wave into spikes, +3 dB crest)
            const double lAct = lowOn.next();
            if (lAct > 0.0) {
                low.tune(std::exp2(lowLogHz.next()), fs);
                const double y = low.run(x, true);
                x += lAct * (y - x);
            } else if (!lowOn.on) {
                low.reset();
            }

            x = driveStage(x);

            const double rAct = ringOn.next();
            if (rAct > 0.0) {
                const double hz = std::exp2(ringLogHz.next());
                const double m = rAct * ringMix.next();
                x *= 1.0 - m + m * std::sin(2.0 * kPi * ringPhase);
                ringPhase += hz / fs;
                ringPhase -= std::floor(ringPhase);
            }

            const double hAct = highOn.next();
            if (hAct > 0.0) {
                high.tune(std::exp2(highLogHz.next()), fs);
                const double y = high.run(x, false);
                x += hAct * (y - x);
            } else if (!highOn.on) {
                high.reset();
            }

            // Tone group level matching. Band cuts, drive and ring change the level by an amount that
            // depends on the voice (how much of it is in the band, how hard it hits the curve), so a
            // fixed make-up gain cannot fit every voice. Scale the group's output so its short-time
            // RMS follows the RMS entering the group (2-pole 15 ms mean-square envelopes on both
            // sides; a 60 Hz ring carrier is only ~3 % undone), bounded by kCompMin / kCompMax, and
            // never so far that the group's peak envelope (instant attack, 150 ms release) goes past
            // 0.9. A slowly varying linear gain: the drive's harmonic colour is unchanged.
            // w fades the matching in and out with the stages, so an idle group is untouched.
            const double w = std::max({lAct, hAct, rAct, std::min(1.0, 20.0 * drive.v)});
            if (w > 0.0) {
                eIn1 += envCoef * (dry * dry - eIn1);
                eIn2 += envCoef * (eIn1 - eIn2);
                eOut1 += envCoef * (x * x - eOut1);
                eOut2 += envCoef * (eOut1 - eOut2);
                pkIn = std::max(std::abs(dry), pkIn * pkRel);
                pkOut = std::max(std::abs(x), pkOut * pkRel);
                if (groupMoving()) guard = guardLen;
                else if (guard > 0) --guard;
                double target = std::sqrt((eIn2 + kFloor) / (eOut2 + kFloor));
                target = std::min(target, 0.9 / (pkOut + 1e-9));  // headroom
                // while a parameter moves (and 60 ms after), never above the input's peak envelope:
                // a cut switching off brings the level back faster than the envelopes follow
                if (guard > 0) target = std::min(target, (pkIn + 1e-9) / (pkOut + 1e-9));
                target = std::clamp(target, kCompMin, kCompMax);
                // falls within 0.5 ms, rises over 30 ms: at a note onset the output envelope lags the
                // input by the filters' group delay, and a ratio of two envelopes started together
                // overshoots for the first milliseconds. Held while the input is silent (< -90 dBFS),
                // so the next note starts from the last measured value.
                if (compFresh) {
                    comp = std::clamp(1.0 / driveSmallGain(drive.target), kCompMin, 1.0);
                    ffDrive = drive.v;
                    ffGain = driveSmallGain(ffDrive);
                    compFresh = false;
                } else if (drive.v != ffDrive) {
                    // feed-forward: the drive moved, so its boost changed by a known factor now, long
                    // before the output envelope shows it (a preset switch to a harder drive)
                    const double gNew = driveSmallGain(drive.v), f = ffGain / gNew;
                    comp = std::clamp(comp * f, kCompMin, kCompMax);
                    eOut1 /= f * f;
                    eOut2 /= f * f;
                    ffDrive = drive.v;
                    ffGain = gNew;
                }
                if (eIn2 > 1e-9) comp += (target < comp ? compDown : compUp) * (target - comp);
                x *= 1.0 + w * (comp - 1.0);
            } else {
                clearEnv();
            }

            const double tAct = tremOn.next();
            if (tAct > 0.0) {
                const double dep = tAct * tremDepth.next();
                x *= 1.0 - dep * (0.5 - 0.5 * std::cos(2.0 * kPi * tremPhase));
                tremPhase += tremHz.next() / fs;
                tremPhase -= std::floor(tremPhase);
            }

            const double eAct = echoOn.next();
            if (eAct > 0.0 || echoFlush > 0) {
                const double D = echoDelay.next();
                const double rp = static_cast<double>(echoW) - D;
                const double fl = std::floor(rp);
                const int64_t ri = static_cast<int64_t>(fl);
                const double fr = rp - fl;
                const double a = echoBuf[static_cast<size_t>(ri & echoMask)];
                const double b = echoBuf[static_cast<size_t>((ri + 1) & echoMask)];
                const double delayed = a + (b - a) * fr;
                const double fb = echoFb.next(), mix = echoMix.next();
                if (eAct > 0.0) {
                    echoBuf[static_cast<size_t>(echoW & echoMask)] = static_cast<float>(x + fb * delayed);
                    x += eAct * mix * delayed;
                    echoFlush = echoMask + 1;  // after switching off, clear one buffer length
                } else {
                    echoBuf[static_cast<size_t>(echoW & echoMask)] = 0.0f;
                    --echoFlush;
                }
                ++echoW;
            }

            const double g = gain.next();
            if (g != 1.0) x *= g;
            if (w > 0.0) x += w * (knee(x) - x);  // peak safety for the tone group (no hard clip)

            const double b = bypass.next();
            if (b > 0.0) x = b * dry + (1.0 - b) * x;
            mono[i] = static_cast<float>(x);
        }
    }
};

VoiceColor::VoiceColor() : impl(new Impl) { impl->prepare(48000.0); }
VoiceColor::~VoiceColor() { delete impl; }
void VoiceColor::prepare(double sampleRate, int /*maxBlockSize*/) { impl->prepare(sampleRate); }
void VoiceColor::reset() { impl->reset(); }
void VoiceColor::setParams(const ColorParams& params) { impl->box.write(params); }
void VoiceColor::process(float* mono, int numSamples) {
    if (mono != nullptr && numSamples > 0) impl->process(mono, numSamples);
}

}  // namespace singdsp
