// singdsp.h - public contract of the SingMode sound-processing core.
// The app (JUCE) and the core (pure C++17, no JUCE) are built by different
// workers against this file. Do not change signatures without the head's OK;
// additions that keep existing code compiling are fine.
#pragma once

#include <array>

namespace singdsp {

enum class Scale { Chromatic = 0, Major = 1, Minor = 2 };
enum class VoiceType { Soprano = 0, AltoTenor = 1, LowMale = 2, Instrument = 3 };

// ---------------------------------------------------------------- pitch correction
struct TuneParams {
    int key = 0;                          // 0 = C ... 11 = B
    Scale scale = Scale::Chromatic;
    std::array<bool, 12> noteEnabled{};   // index = pitch class (0 = C); true = allowed target
    float retuneSpeed = 20.0f;            // 0 (instant, robotic) ... 400 (slow, natural), in ms
    float humanize = 0.0f;                // 0 ... 100, relaxes correction on sustained notes
    float flexTune = 0.0f;                // 0 ... 100, leaves notes alone until near a target
    float naturalVibrato = 0.0f;          // -12 ... +12, scales the singer's own vibrato
    int transpose = 0;                    // -12 ... +12 semitones
    float detuneHz = 440.0f;              // reference pitch of A4
    VoiceType voice = VoiceType::AltoTenor;
    float tracking = 50.0f;               // 0 (relaxed) ... 100 (choosy)
    bool bypass = false;
    // --- phase 2 additions (defaults reproduce phase 1 behaviour exactly)
    bool formant = true;                  // true: keep the vocal formants when the pitch moves;
                                          // false: formants move with the pitch (chipmunk / giant)
    float throat = 1.0f;                  // 0.5 ... 2.0 vocal-tract length; 1 = unchanged,
                                          // > 1 longer throat (darker), < 1 shorter (brighter)
    // --- phase 3 addition (default reproduces phase 2 behaviour exactly)
    bool snap = true;                     // true: pull the pitch to the allowed notes (auto-tune);
                                          // false: leave the melody and speech intonation alone and
                                          // only apply transpose, formant and throat (voice changer).
                                          // With snap = false the key, scale, noteEnabled, retuneSpeed,
                                          // humanize, flexTune and naturalVibrato fields are ignored.
};

// Fills noteEnabled from key + scale (Chromatic enables all 12).
void applyScale(TuneParams& params);

struct TuneMeter {
    bool voiced = false;          // a pitch is currently detected
    float detectedHz = 0.0f;      // input pitch
    int detectedMidi = -1;        // nearest MIDI note of the input
    int targetMidi = -1;          // note being pulled to
    float centsOff = 0.0f;        // input deviation from target, -100 ... +100
    float correctionCents = 0.0f; // correction applied right now
};

class PitchCorrector {
public:
    PitchCorrector();
    ~PitchCorrector();
    PitchCorrector(const PitchCorrector&) = delete;
    PitchCorrector& operator=(const PitchCorrector&) = delete;

    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    // May be called from a non-audio thread at any time (no locks, no allocation).
    void setParams(const TuneParams& params);
    // In-place, mono, real-time safe (no allocation, no locks, no I/O).
    void process(float* mono, int numSamples);
    // Safe to read from the UI thread.
    TuneMeter meter() const;
    // Fixed processing delay introduced by process().
    int latencySamples() const;

private:
    struct Impl;
    Impl* impl;
};

// ---------------------------------------------------------------- noise gate
struct GateParams {
    float thresholdDb = -45.0f;
    float attackMs = 2.0f;
    float holdMs = 120.0f;
    float releaseMs = 150.0f;
    float rangeDb = -60.0f;  // attenuation when closed
    bool bypass = false;
};

class NoiseGate {
public:
    NoiseGate();
    ~NoiseGate();
    NoiseGate(const NoiseGate&) = delete;
    NoiseGate& operator=(const NoiseGate&) = delete;

    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void setParams(const GateParams& params);
    void process(float* mono, int numSamples);
    float gainReductionDb() const;  // for the UI, <= 0

private:
    struct Impl;
    Impl* impl;
};

// ---------------------------------------------------------------- live harmony (phase 2)
// Generates up to two extra voices that follow the singer in the song's scale.
// Input is the same gated, uncorrected mono voice that feeds PitchCorrector.
// Output is the harmony voices only (no lead), stereo, delayed by exactly the
// same amount as PitchCorrector so the app can simply add both together.
struct HarmonyVoice {
    bool enabled = false;
    int degrees = 2;         // scale steps from the lead: +2 = a third above, +4 = a fifth above,
                             // -2 = a third below, +7 = an octave above. In Chromatic scale the
                             // value is read as semitones instead.
    float levelDb = -9.0f;   // level relative to the lead
    float pan = 0.0f;        // -1 (left) ... +1 (right)
};

struct HarmonyParams {
    bool enabled = false;
    int key = 0;                           // 0 = C ... 11 = B
    Scale scale = Scale::Major;
    std::array<HarmonyVoice, 2> voices{};
    float retuneSpeed = 40.0f;             // how tightly the voices snap to scale notes, in ms
    float detuneCents = 6.0f;              // small fixed offset per voice so it does not sound cloned
    float delayMs = 12.0f;                 // extra per-voice lag (0 ... 30) for a natural double
    float detuneHz = 440.0f;               // reference pitch of A4
    VoiceType voice = VoiceType::AltoTenor;
    float tracking = 50.0f;
    bool formant = true;                   // keep formants (recommended for harmony)
    int transpose = 0;                     // -12 ... +12 semitones; set to TuneParams::transpose so the
                                           // voices stay the same scale steps away from the transposed lead
};

class Harmonizer {
public:
    Harmonizer();
    ~Harmonizer();
    Harmonizer(const Harmonizer&) = delete;
    Harmonizer& operator=(const Harmonizer&) = delete;

    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void setParams(const HarmonyParams& params);   // any thread, lock-free
    // Real-time safe. outLeft/outRight receive the harmony voices only.
    // When disabled or unvoiced the output fades to silence without clicks.
    void process(const float* monoIn, float* outLeft, float* outRight, int numSamples);
    // Equals PitchCorrector::latencySamples() at the same sample rate
    // (the per-voice delayMs comes on top and is audible on purpose).
    int latencySamples() const;

private:
    struct Impl;
    Impl* impl;
};

// ---------------------------------------------------------------- voice colour (phase 3)
// Character effects for the voice changer (telephone, radio, robot, cave ...).
// Runs on the mono voice after PitchCorrector. Adds no latency. Every stage is
// off at its default value, and a default-constructed ColorParams is a bit-exact
// pass-through.
struct ColorParams {
    bool bypass = true;
    float lowCutHz = 0.0f;        // 0 = off; high-pass corner (telephone is about 300)
    float highCutHz = 0.0f;       // 0 = off; low-pass corner (telephone is about 3400)
    float drive = 0.0f;           // 0 ... 1 soft saturation (radio, megaphone)
    float ringHz = 0.0f;          // 0 = off; ring-modulator frequency (robot is about 30 ... 80)
    float ringMix = 1.0f;         // 0 ... 1 share of the ring-modulated signal
    float tremoloHz = 0.0f;       // 0 = off; amplitude wobble rate
    float tremoloDepth = 0.0f;    // 0 ... 1
    float echoMs = 0.0f;          // 0 = off ... 500; single feedback echo
    float echoFeedback = 0.3f;    // 0 ... 0.9
    float echoMix = 0.3f;         // 0 ... 1
    float outGainDb = 0.0f;       // make-up gain so a preset stays as loud as the dry voice
};

class VoiceColor {
public:
    VoiceColor();
    ~VoiceColor();
    VoiceColor(const VoiceColor&) = delete;
    VoiceColor& operator=(const VoiceColor&) = delete;

    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void setParams(const ColorParams& params);   // any thread, lock-free; changes are smoothed
    // In-place, mono, real-time safe. Echo tails keep ringing after the input stops.
    void process(float* mono, int numSamples);

private:
    struct Impl;
    Impl* impl;
};

// ---------------------------------------------------------------- music key shift (phase 4)
// Moves the key of a finished mix (the backing track, the recorded harmony track) by whole
// semitones without changing its tempo or length. Not for the live voice: PitchCorrector
// does that with far less delay. The app runs this ahead of time on a whole file from a
// background thread, so quality comes before speed and the delay may be large.
class MusicShifter {
public:
    MusicShifter();
    ~MusicShifter();
    MusicShifter(const MusicShifter&) = delete;
    MusicShifter& operator=(const MusicShifter&) = delete;

    // numChannels is 1 or 2. Stereo is processed so that the image stays put
    // (centred content stays centred, mono-compatible).
    void prepare(double sampleRate, int numChannels, int maxBlockSize);
    void reset();
    // -12 ... +12. Call before feeding audio; 0 is a bit-exact pass-through
    // (still delayed by latencySamples()).
    void setSemitones(int semitones);
    // Non-interleaved, numChannels pointers each. Writes exactly numSamples per channel,
    // delayed by latencySamples(); feed latencySamples() of silence at the end to flush.
    // No allocation after prepare().
    void process(const float* const* in, float* const* out, int numSamples);
    // Constant for a given sample rate, independent of the semitone setting.
    int latencySamples() const;

private:
    struct Impl;
    Impl* impl;
};

// ---------------------------------------------------------------- voice tone (phase 5)
// Vocal EQ for the voice line (talk and sing mode share one setting): low cut, low shelf,
// three bells, high shelf. Zero latency (minimum-phase IIR, no look-ahead). Shelves and bells
// are de-cramped biquads: poles by the matched z-transform (Vicanek 2016), the numerator
// fitted by least squares (on Vicanek's phi basis) to the RBJ Cookbook analog prototype's
// magnitude on a log grid (20 Hz ... 20 kHz plus points around the band frequency); where that
// fits worse than the plain Cookbook (bilinear) filter, or the band is below fs / 480, the
// Cookbook filter is used. The low cut (<= 300 Hz) is the RBJ bilinear high-pass (Butterworth,
// one or two sections). Every value glides (~20 ms, the same for any block size).
// With every gain at exactly 0 dB, the low cut off, no glide running and no level correction
// the output is the input bit for bit.
enum class ToneBandKind { LowCut = 0, LowShelf = 1, Bell = 2, HighShelf = 3 };

struct ToneBand {
    bool on = true;
    float freqHz = 1000.0f;   // low cut 20 ... 300, others 20 ... 20000
    float gainDb = 0.0f;      // -12 ... +12 (not used by the low cut)
    float q = 1.0f;           // bells 0.3 ... 8, shelves 0.3 ... 2 (not used by the low cut)
};

struct ToneParams {
    static constexpr int kBands = 6;   // 0 low cut, 1 low shelf, 2 ... 4 bells, 5 high shelf
    bool bypass = false;      // compare: the dry voice (glides, no click)
    bool autoLevel = true;    // keep the K-weighted loudness of the voice the same as before the EQ
    int lowCutSlope = 12;     // 12 or 24 dB/oct
    std::array<ToneBand, kBands> bands;
    ToneParams();             // the vocal defaults (all gains 0 dB, low cut off)
    static ToneBandKind kind(int band);
    static ToneBand defaultBand(int band);
    // clamps every field into its range (frequencies, gains, Q, slope)
    void clamp();
    // true when the EQ changes nothing (bit-exact pass-through)
    bool isNeutral() const;
};

class VoiceTone {
public:
    VoiceTone();
    ~VoiceTone();
    VoiceTone(const VoiceTone&) = delete;
    VoiceTone& operator=(const VoiceTone&) = delete;

    // numChannels 1 or 2 (the channels share settings and the level correction)
    void prepare(double sampleRate, int maxBlockSize, int numChannels);
    void reset();
    void setParams(const ToneParams& params);   // any thread, lock-free; changes glide
    // In-place, real-time safe (no allocation, no locks). channels[0 .. numChannels-1].
    void process(float* const* channels, int numChannels, int numSamples);
    int latencySamples() const { return 0; }
    // level correction applied right now (dB, 0 when autoLevel is off)
    float levelCorrectionDb() const;

    // ---- responses (any thread, no state): the EQ alone, without the level correction
    static double responseDb(const ToneParams& p, double hz, double sampleRate);           // as processed (matched)
    static double bilinearResponseDb(const ToneParams& p, double hz, double sampleRate);   // plain RBJ bilinear (reference)
    static double analogResponseDb(const ToneParams& p, double hz);                         // RBJ analog prototypes
    // one band alone (other bands ignored), as processed
    static double bandResponseDb(const ToneParams& p, int band, double hz, double sampleRate);
    // responseDb() at `count` frequencies with each band designed once (for drawing a curve)
    static void responseCurveDb(const ToneParams& p, const double* hz, double* outDb, int count, double sampleRate);

private:
    struct Impl;
    Impl* impl;
};

// Automatic tone matching: listens to the microphone (from a non-audio thread), keeps the
// long-term average spectrum (LTAS) of voiced speech frames only, and fits the five tone bands
// so the LTAS moves toward a speech target (Byrne et al. 1994 LTASS shape; below 180 Hz a
// low- and a high-voice variant are blended by the median F0 between 150 and 180 Hz). Nothing is stored except running sums in memory.
struct ToneMatchResult {
    enum class Status { Ok = 0, TooLittleVoice = 1, TooNoisy = 2 };
    Status status = Status::TooLittleVoice;
    std::array<float, ToneParams::kBands> gainDb{};   // suggested gains (index 0, the low cut, stays 0)
    std::array<float, ToneParams::kBands> rawDb{};    // the full least-squares fit before the share / clamp
    float share = 0.65f;          // part of the fitted correction that is applied
    float voicedSeconds = 0.0f;
    float f0Hz = 0.0f;            // median F0 of the voiced frames
    bool highVoice = false;       // mostly the high-voice target (blend weight >= 0.5, F0 >= 165 Hz)
    float speechDb = -120.0f;     // median level of the voiced frames (dBFS)
    float noiseDb = -120.0f;      // noise floor (dBFS) from the non-speech frames; -120 when there were too few
    // 1/3-octave view (31 bands, 20 Hz ... 20 kHz) for the "before / after" display:
    // difference to the target in dB (0 = on target), before and after the suggested EQ
    static constexpr int kThirds = 31;
    std::array<float, kThirds> beforeDb{}, afterDb{};
    std::array<bool, kThirds> used{};   // bands that took part in the fit
};

class ToneMatcher {
public:
    ToneMatcher();
    ~ToneMatcher();
    ToneMatcher(const ToneMatcher&) = delete;
    ToneMatcher& operator=(const ToneMatcher&) = delete;

    void prepare(double sampleRate);   // allocates; then push() does not
    void reset();
    void setGateDb(float thresholdDb);   // frames quieter than this are not speech (the app's gate)
    void push(const float* mono, int numSamples);
    double secondsHeard() const;
    double voicedSeconds() const;
    // fit for the bands of `current` (frequencies and Q kept, gains replaced)
    ToneMatchResult result(const ToneParams& current) const;
    static double thirdOctaveHz(int k);           // k = 0 ... 30 -> 20 Hz ... 20 kHz
    static double targetDb(int k, bool highVoice);  // relative target level of that band

private:
    struct Impl;
    Impl* impl;
};

const char* version();

}  // namespace singdsp
