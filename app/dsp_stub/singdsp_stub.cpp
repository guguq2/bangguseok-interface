// singdsp_stub.cpp - pass-through implementation of singdsp.h.
// Pitch correction passes the voice unchanged (latency 0); the noise gate is a
// simple envelope gate. Replaced by the real core when SINGMODE_USE_REAL_DSP=ON.
#include <singdsp/singdsp.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace singdsp {

void applyScale(TuneParams& params)
{
    static const int majorSteps[7] = { 0, 2, 4, 5, 7, 9, 11 };
    static const int minorSteps[7] = { 0, 2, 3, 5, 7, 8, 10 };

    if (params.scale == Scale::Chromatic) {
        params.noteEnabled.fill(true);
        return;
    }
    params.noteEnabled.fill(false);
    const int* steps = params.scale == Scale::Major ? majorSteps : minorSteps;
    const int key = ((params.key % 12) + 12) % 12;
    for (int i = 0; i < 7; ++i)
        params.noteEnabled[(size_t) ((key + steps[i]) % 12)] = true;
}

// ---------------------------------------------------------------- PitchCorrector
// Pure delay of 10 ms (like a real corrector's latency, so the app's latency handling can be
// tested offline). Pitch, snap, transpose, formant and throat are ignored.
struct PitchCorrector::Impl {
    std::atomic<bool> bypass { false };
    std::vector<float> ring;
    size_t pos = 0;
    int latency = 480;
};

PitchCorrector::PitchCorrector() : impl(new Impl()) { prepare(48000.0, 512); }
PitchCorrector::~PitchCorrector() { delete impl; }
void PitchCorrector::prepare(double sampleRate, int)
{
    impl->latency = (int) std::lround(0.010 * (sampleRate > 0 ? sampleRate : 48000.0));
    impl->ring.assign((size_t) impl->latency, 0.0f);
    impl->pos = 0;
}
void PitchCorrector::reset() { std::fill(impl->ring.begin(), impl->ring.end(), 0.0f); impl->pos = 0; }
void PitchCorrector::setParams(const TuneParams& params) { impl->bypass.store(params.bypass); }
void PitchCorrector::process(float* mono, int numSamples)
{
    auto& s = *impl;
    for (int i = 0; i < numSamples; ++i) {
        const float x = mono[i];
        mono[i] = s.ring[s.pos];
        s.ring[s.pos] = x;
        s.pos = (s.pos + 1) % s.ring.size();
    }
}
TuneMeter PitchCorrector::meter() const { return {}; }
int PitchCorrector::latencySamples() const { return impl->latency; }

// ---------------------------------------------------------------- NoiseGate
struct NoiseGate::Impl {
    double sampleRate = 48000.0;
    std::atomic<float> thresholdDb { -45.0f }, attackMs { 2.0f }, holdMs { 120.0f },
                       releaseMs { 150.0f }, rangeDb { -60.0f };
    std::atomic<bool> bypass { false };
    std::atomic<float> reductionDb { 0.0f };

    float env = 0.0f;     // peak envelope of the input
    float gain = 1.0f;    // current gate gain (linear)
    int holdLeft = 0;
};

NoiseGate::NoiseGate() : impl(new Impl()) {}
NoiseGate::~NoiseGate() { delete impl; }

void NoiseGate::prepare(double sampleRate, int)
{
    impl->sampleRate = sampleRate > 0 ? sampleRate : 48000.0;
    reset();
}

void NoiseGate::reset()
{
    impl->env = 0.0f;
    impl->gain = 1.0f;
    impl->holdLeft = 0;
    impl->reductionDb.store(0.0f);
}

void NoiseGate::setParams(const GateParams& p)
{
    impl->thresholdDb.store(p.thresholdDb);
    impl->attackMs.store(std::max(0.05f, p.attackMs));
    impl->holdMs.store(std::max(0.0f, p.holdMs));
    impl->releaseMs.store(std::max(1.0f, p.releaseMs));
    impl->rangeDb.store(std::min(0.0f, p.rangeDb));
    impl->bypass.store(p.bypass);
}

void NoiseGate::process(float* mono, int numSamples)
{
    auto& s = *impl;
    const double sr = s.sampleRate;
    const float thr = std::pow(10.0f, s.thresholdDb.load() / 20.0f);
    const float floorGain = std::pow(10.0f, s.rangeDb.load() / 20.0f);
    const float atk = 1.0f - (float) std::exp(-1.0 / (0.001 * s.attackMs.load() * sr));
    const float rel = 1.0f - (float) std::exp(-1.0 / (0.001 * s.releaseMs.load() * sr));
    const float envRel = 1.0f - (float) std::exp(-1.0 / (0.010 * sr));  // 10 ms detector release
    const int holdSamples = (int) (0.001 * s.holdMs.load() * sr);
    const bool bypass = s.bypass.load();

    for (int i = 0; i < numSamples; ++i) {
        const float a = std::fabs(mono[i]);
        s.env = a > s.env ? a : s.env + envRel * (a - s.env);

        float target;
        if (bypass || s.env >= thr) {
            target = 1.0f;
            s.holdLeft = holdSamples;
        } else if (s.holdLeft > 0) {
            target = 1.0f;
            --s.holdLeft;
        } else {
            target = floorGain;
        }
        s.gain += (target > s.gain ? atk : rel) * (target - s.gain);
        mono[i] *= s.gain;
    }
    s.reductionDb.store(20.0f * std::log10(std::max(1.0e-6f, s.gain)));
}

float NoiseGate::gainReductionDb() const { return std::min(0.0f, impl->reductionDb.load()); }

// ---------------------------------------------------------------- Harmonizer
// Silent stand-in until the real core lands: outputs nothing, latency like PitchCorrector.
struct Harmonizer::Impl { int latency = 480; };

Harmonizer::Harmonizer() : impl(new Impl()) {}
Harmonizer::~Harmonizer() { delete impl; }
void Harmonizer::prepare(double sampleRate, int) { impl->latency = (int) std::lround(0.010 * (sampleRate > 0 ? sampleRate : 48000.0)); }
void Harmonizer::reset() {}
void Harmonizer::setParams(const HarmonyParams&) {}
void Harmonizer::process(const float*, float* outLeft, float* outRight, int numSamples)
{
    std::fill(outLeft, outLeft + numSamples, 0.0f);
    std::fill(outRight, outRight + numSamples, 0.0f);
}
int Harmonizer::latencySamples() const { return impl->latency; }

// ---------------------------------------------------------------- VoiceColor
// Pass-through stand-in (the real effects come with the core); no latency, like the contract.
struct VoiceColor::Impl {};

VoiceColor::VoiceColor() : impl(new Impl()) {}
VoiceColor::~VoiceColor() { delete impl; }
void VoiceColor::prepare(double, int) {}
void VoiceColor::reset() {}
void VoiceColor::setParams(const ColorParams&) {}
void VoiceColor::process(float*, int) {}

// key shift stand-in: no pitch change at all, only the contract's delay (so the app's trimming,
// lengths and swapping can be tested) and, when the semitones are not 0, half the level as a
// marker the tests can see; the real one comes from the core
struct MusicShifter::Impl {
    static constexpr int delay = 4096;
    int channels = 2;
    float gain = 1.0f;
    std::vector<std::vector<float>> line;   // per channel, delay samples
    int pos = 0;
};

MusicShifter::MusicShifter() : impl(new Impl()) {}
MusicShifter::~MusicShifter() { delete impl; }
void MusicShifter::prepare(double, int numChannels, int)
{
    impl->channels = std::clamp(numChannels, 1, 2);
    impl->line.assign((size_t) impl->channels, std::vector<float>(Impl::delay, 0.0f));
    impl->pos = 0;
}
void MusicShifter::reset()
{
    for (auto& l : impl->line) std::fill(l.begin(), l.end(), 0.0f);
    impl->pos = 0;
}
void MusicShifter::setSemitones(int s) { impl->gain = s == 0 ? 1.0f : 0.5f; }
void MusicShifter::process(const float* const* in, float* const* out, int numSamples)
{
    for (int i = 0; i < numSamples; ++i) {
        for (int c = 0; c < impl->channels; ++c) {
            auto& l = impl->line[(size_t) c];
            const float x = in[c][i];
            out[c][i] = l[(size_t) impl->pos] * impl->gain;
            l[(size_t) impl->pos] = x;
        }
        impl->pos = (impl->pos + 1) % Impl::delay;
    }
}
int MusicShifter::latencySamples() const { return Impl::delay; }

// voice tone stand-in: pass-through, nothing to match
ToneParams::ToneParams() { for (int i = 0; i < kBands; ++i) bands[(size_t) i] = defaultBand(i); }
ToneBandKind ToneParams::kind(int band)
{
    return band <= 0 ? ToneBandKind::LowCut : band == 1 ? ToneBandKind::LowShelf : band >= kBands - 1 ? ToneBandKind::HighShelf : ToneBandKind::Bell;
}
ToneBand ToneParams::defaultBand(int band)
{
    static const float f[kBands] = { 80.0f, 120.0f, 300.0f, 1200.0f, 4000.0f, 12000.0f };
    return { band > 0, f[std::clamp(band, 0, kBands - 1)], 0.0f, 1.0f };
}
void ToneParams::clamp() {}
bool ToneParams::isNeutral() const { return true; }
struct VoiceTone::Impl {};
VoiceTone::VoiceTone() : impl(new Impl()) {}
VoiceTone::~VoiceTone() { delete impl; }
void VoiceTone::prepare(double, int, int) {}
void VoiceTone::reset() {}
void VoiceTone::setParams(const ToneParams&) {}
void VoiceTone::process(float* const*, int, int) {}
float VoiceTone::levelCorrectionDb() const { return 0.0f; }
double VoiceTone::responseDb(const ToneParams&, double, double) { return 0.0; }
double VoiceTone::bilinearResponseDb(const ToneParams&, double, double) { return 0.0; }
double VoiceTone::analogResponseDb(const ToneParams&, double) { return 0.0; }
double VoiceTone::bandResponseDb(const ToneParams&, int, double, double) { return 0.0; }
struct ToneMatcher::Impl { double fs = 48000.0; long long n = 0; };
ToneMatcher::ToneMatcher() : impl(new Impl()) {}
ToneMatcher::~ToneMatcher() { delete impl; }
void ToneMatcher::prepare(double sr) { impl->fs = sr; impl->n = 0; }
void ToneMatcher::reset() { impl->n = 0; }
void ToneMatcher::setGateDb(float) {}
void ToneMatcher::push(const float*, int n) { impl->n += n; }
double ToneMatcher::secondsHeard() const { return impl->n / impl->fs; }
double ToneMatcher::voicedSeconds() const { return 0.0; }
ToneMatchResult ToneMatcher::result(const ToneParams&) const { return {}; }
double ToneMatcher::thirdOctaveHz(int k) { return 1000.0 * std::pow(2.0, (k - 17) / 3.0); }
double ToneMatcher::targetDb(int, bool) { return 0.0; }

const char* version() { return "singdsp-stub 0.4 (10 ms delay, silent harmony, pass-through colour, key shift = delay only)"; }

}  // namespace singdsp
