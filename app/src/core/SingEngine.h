// SingEngine.h - the device-independent audio engine.
//   mic (mono) -> gate -> [talk: the voice as is, or mixed with the voice changer (PitchCorrector(snap off) ->
//                             VoiceColor); 목소리 톤 on that mix]
//                       / [sing: PitchCorrector + Harmonizer -> VoiceColor (voice changer) -> 목소리 톤 -> reverb] -> crossfade
//   목소리 톤 = VoiceTone, the same settings in both modes, zero latency: after the tuning / changer (which
//   track the voice as it comes in) and before the reverb, as in a vocal chain
//   voice  = talk / sing crossfade
//   소리 길 (routing, see Routing.h): sources voice / MR / harmony track / program's sound, each with an
//   on switch and a level per bus, then a bus master (+ mute):
//   B1 (send) = the device that runs this engine (same device as the microphone), written directly
//              (+ latency click). At the default routing it is exactly the old send mix.
//   A1, A2    = separately clocked outputs (headphones, speakers): their mix -> DriftBridge -> device
//   record  = B1 (before the latency click), voice, raw mic, backing -> RecordTap (lock-free)
// processBlock() is real-time safe: no allocation, no locks, no I/O.
#pragma once

#include "core/DriftBridge.h"
#include "core/DriftFifo.h"
#include "core/LatencyProbe.h"
#include "core/MrPlayer.h"
#include "core/Recorder.h"
#include "core/Routing.h"
#include "core/Settings.h"
#include "core/ToneTaps.h"
#include "core/VoicePresets.h"

#include <juce_dsp/juce_dsp.h>
#include <singdsp/singdsp.h>

#include <atomic>
#include <vector>

namespace sm {

// lock-free hand-over of the latest value from one writer thread to the audio thread
template <typename T>
class TripleBuffer {
public:
    void write(const T& v)   // writer thread only
    {
        slots[(size_t) w] = v;
        w = back.exchange(w | kFresh) & 3;
    }
    bool read(T& out)        // audio thread only; false = nothing new since the last read
    {
        if ((back.load() & kFresh) == 0) return false;
        r = back.exchange(r) & 3;
        out = slots[(size_t) r];
        return true;
    }

private:
    static constexpr int kFresh = 4;
    std::array<T, 3> slots {};
    std::atomic<int> back { 1 };
    int w = 0, r = 2;
};

// everything the voice path needs from the settings, worked out on the writer's thread
struct VoiceSetup {
    singdsp::TuneParams sing;        // auto-tune (sing mode), preset move added to the transpose
    singdsp::TuneParams talk;        // voice changer (talk mode): snap off, or held on a note
    singdsp::HarmonyParams harmony;  // transpose = the sing transpose (follows the preset too)
    singdsp::ColorParams color;      // VoiceColor in both modes
    bool changer = false;            // a preset other than "original" is chosen
    int preset = 0;
    int semitones = 0;
    bool formant = true;
    bool snap = false;   // talk mode: hold one note (robot)
    int lockNote = -1;
    // changes that move the pitch or switch the changer go through a short fade (no click)
    bool needsFade(const VoiceSetup& o) const
    {
        return changer != o.changer || preset != o.preset || semitones != o.semitones || formant != o.formant || snap != o.snap
            || lockNote != o.lockNote;
    }
};

// the routing values the audio thread needs, worked out on the writer's thread (Routing.h). The cells
// stored under old keys (voice/MR/program -> B1, voice/MR -> A1) keep their own atomics for the level;
// their on switches are here.
struct RouteMix {
    bool on[kRouteSrcs][kRouteBuses] {};
    float gain[kRouteSrcs][kRouteBuses] {};   // linear
    float bus[kRouteBuses] {};                // master, 0 when muted
    RouteMix();
};

class SingEngine {
public:
    explicit SingEngine(bool mrBackgroundThread = true);

    // not real-time: call before processing starts (device about-to-start)
    void prepare(double sampleRate, int maxBlockSize);
    double sampleRate() const { return sr.load(); }

    // ---- parameters (any thread)
    void setMode(Mode m);
    Mode mode() const { return (Mode) modeTarget.load(); }
    void setTune(const singdsp::TuneParams& p);   // auto-tune only (no voice changer); prefer applySettings
    void setReverb(float amount01) { reverbAmount.store(juce::jlimit(0.0f, 1.0f, amount01)); }
    void setGateThreshold(float db) { gateThreshold.store(db); }
    void setMrVolume(float v) { mrVolume.store(juce::jlimit(0.0f, 1.0f, v)); }
    // microphone sensitivity: before the gate, pitch detection and the raw recording (smoothed)
    void setInputGainDb(float db) { inputGainTarget.store(juce::Decibels::decibelsToGain(juce::jlimit(-24.0f, 12.0f, db))); }
    // processed voice (lead + harmony + reverb) into the send mix (smoothed); 0 dB = as before
    void setVoiceVolumeDb(float db) { voiceVolTarget.store(juce::Decibels::decibelsToGain(juce::jlimit(-24.0f, 6.0f, db))); }
    void setMonitorMix(bool voiceOn, float voiceVol, bool mrOn, float mrVol);
    void setMonitorActive(bool on) { setBusActive(BusA1, on); }

    // ---- 소리 길 (any thread): the routing table (part of applySettings), and the program's sound kept
    // off one bus (its device is what the captured program listens to: the loop would feed back)
    void setRouting(const AppSettings& s);
    void setProgramBlocked(int bus, bool blocked) { if (validBus(bus)) progBlocked[bus].store(blocked); }
    bool isProgramBlocked(int bus) const { return validBus(bus) && progBlocked[bus].load(); }
    // A buses: the device callback marks its bus active while it pulls from busBridge(bus)
    void setBusActive(int bus, bool on) { if (validBus(bus) && bus != BusB1) busActive[bus].store(on); }
    bool isBusActive(int bus) const { return validBus(bus) && busActive[bus].load(); }
    DriftBridge& busBridge(int bus) { return bridges[(size_t) (validBus(bus) ? bus : BusA1)]; }
    const DriftBridge& busBridge(int bus) const { return bridges[(size_t) (validBus(bus) ? bus : BusA1)]; }
    // per-bus meters (linear, ~300 ms decay): before the master (pre) and after it (post, before the
    // soft clipper); clips = blocks whose post peak reached 0 dBFS
    float busPeak(int bus, bool post) const { return validBus(bus) ? (post ? busPost[bus] : busPre[bus]).load(std::memory_order_relaxed) : 0.0f; }
    int busClipCount(int bus) const { return validBus(bus) ? busClips[bus].load(std::memory_order_relaxed) : 0; }
    static bool validBus(int bus) { return bus >= 0 && bus < kRouteBuses; }
    void setHarmony(bool on, const singdsp::TuneParams& tune, const std::array<singdsp::HarmonyVoice, 2>& voices);
    void setHarmonyTrackVolume(float v) { harmTrackVolume.store(juce::jlimit(0.0f, 1.0f, v)); }

    // ---- other program's sound (process loop-back). The capture thread pushes into loopFifo()
    // at loopCaptureRate; the engine pulls, delays and mixes it into the send output only.
    static constexpr double loopCaptureRate = 48000.0;
    DriftFifo& loopFifo() { return lpFifo; }
    void setLoopActive(bool on) { if (on && !loopActive.load()) lpFifo.requestReset(); loopActive.store(on); }
    bool isLoopActive() const { return loopActive.load(); }
    void setLoopMix(float volume, bool alsoInTalk) { loopVolume.store(juce::jlimit(0.0f, 1.0f, volume)); loopInTalk.store(alsoInTalk); }
    // total delay wanted from "captured" to "sent" (the FIFO's own fill is part of it)
    void setLoopDelayMs(double ms) { loopDelayMs.store(juce::jmax(0.0, ms)); }
    // the FIFO holds target + one pull (fill after a pull = target)
    int loopFifoFrames() const { return lpFifo.targetFrames() + maxBlock; }
    double loopFifoLatencyMs() const { return 1000.0 * loopFifoFrames() / sr.load(); }
    double loopAppliedDelayMs() const { return 1000.0 * (loopFifoFrames() + loopDelayNow.load()) / sr.load(); }

    // ---- tests: replace the Harmonizer by a fake (set before processing starts)
    using HarmonyHook = void (*)(void* ctx, const float* in, float* left, float* right, int n);
    void setHarmonyHookForTest(HarmonyHook fn, void* ctx) { hook = fn; hookCtx = ctx; }
    bool isMonitorActive() const { return busActive[BusA1].load(); }
    void applySettings(const AppSettings& s);

    // ---- audio thread. mic may be nullptr (silence). outR may be nullptr.
    void processBlock(const float* mic, float* outL, float* outR, int numSamples, double callbackTimeSec = 0.0);

    // ---- meters (UI): linear peaks with ~300 ms decay. Clip counters go up each block whose peak
    // reaches 0 dBFS (send: before the soft clipper, so overs show although the output never exceeds 1)
    enum Meter { MeterMic, MeterVoice, MeterMr, MeterSend, kMeters };
    float meterPeak(int m) const { return meters[m].load(std::memory_order_relaxed); }
    int clipCount(int m) const { return clips[m].load(std::memory_order_relaxed); }
    float micPeak() const { return micPeakLevel.load(); }     // linear, decays (after the input gain)
    float sendPeak() const { return sendPeakLevel.load(); }
    float modeMix() const { return modeGainNow.load(); }      // 0 talk ... 1 sing
    int latencySamples() const { return corrector.latencySamples(); }   // the sing path (PitchCorrector)
    // the voice path's delay in the mode being switched to: sing = latencySamples(), talk = 0 for the
    // original voice or the voice changer's PitchCorrector delay with a preset
    int voiceLatencySamples() const
    {
        if (mode() == Mode::Sing) return corrector.latencySamples();
        return changerWanted.load() ? changer.latencySamples() : 0;
    }
    // tests: the voice setup the audio thread applied last, and the talk path's changer mix (0 ... 1)
    const VoiceSetup& appliedVoiceForTest() const { return applied; }
    float changerMixForTest() const { return chGain; }
    bool voiceFadeBusyForTest() const { return fadeStage != 0; }
    singdsp::TuneMeter tuneMeter() const { return corrector.meter(); }
    float gateReductionDb() const { return gate.gainReductionDb(); }
    int nonFiniteCount() const { return nonFinite.load(); }

    // ---- 목소리 톤: the voice before / after the EQ (mono sums) for the spectrum display, and the
    // microphone (after the input gain, before the gate) for 목소리 맞추기. Push only while wanted.
    FloatTap& toneScope() { return scope; }
    FloatTap& micTap() { return micTapBuf; }
    float toneLevelDb() const { return toneLevel.load(std::memory_order_relaxed); }   // level correction now

    MrPlayer& mr() { return player; }
    const MrPlayer& mr() const { return player; }
    DriftBridge& monitorFifo() { return bridges[BusA1]; }   // A1 (the old monitor)
    LatencyProbe& probe() { return latProbe; }
    // recording: mix (what is sent), voice, raw microphone, backing. The raw microphone is delayed
    // exactly like the voice path: 0 in talk mode, latencySamples() in sing mode, crossfaded with the mode
    RecordTap& recordTap() { return recTap; }

private:
    void processChunk(const float* mic, float* outL, float* outR, int n, double t);
    void applyVoice(const VoiceSetup& v, bool startingChanger);   // audio thread (or prepare)
    void publishVoice(const AppSettings& s);

    RecordTap recTap;
    std::vector<float> rcMixL, rcMixR, rcVL, rcVR, rcRaw, rcBL, rcBR;
    std::vector<float> rawNow, rawLate, rawChg;   // raw microphone as is / held back by the sing / changer latency
    std::vector<float> rawDly;       // raw microphone delay line (power-of-two ring)
    uint32_t rawMask = 0, rawPos = 0;
    singdsp::NoiseGate gate;
    singdsp::PitchCorrector corrector;
    singdsp::PitchCorrector changer;              // voice changer in talk mode (runs only while needed)
    singdsp::VoiceColor colorTalk, colorL, colorR;
    TripleBuffer<VoiceSetup> voiceIn;
    VoiceSetup applied, pending;
    bool hasPending = false;
    std::atomic<bool> changerWanted { false };
    // fade for voice changes: 0 idle, 1 down, 2 hold (new parameters settle), 3 up
    int fadeStage = 0, fadeHold = 0;
    float dipGain = 1.0f;   // sing lead + harmony (to silence and back)
    float chGain = 0.0f;    // talk: 0 = original voice ... 1 = changed voice
    std::vector<float> talkFx, dipArr, chArr;
    singdsp::Harmonizer harm;
    singdsp::VoiceTone toneTalk, toneSing;   // the same settings; both always run (no restart on a mode switch)
    FloatTap scope { 1 << 15, 2 }, micTapBuf { 1 << 17, 1 };
    std::vector<float> vlA, vrA, mgA, scPre, scPost, talkV;
    std::atomic<float> toneLevel { 0.0f };
    juce::dsp::Reverb reverb;
    MrPlayer player;
    DriftFifo lpFifo;
    std::array<DriftBridge, kRouteBuses> bridges;   // A1, A2 (the B1 slot is unused)
    LatencyProbe latProbe;

    std::atomic<double> sr { 48000.0 };
    int maxBlock = 0;
    std::vector<float> voice, sing, revL, revR, mrL, mrR, hL, hR, thL, thR, lpL, lpR;
    std::array<std::vector<float>, kRouteBuses> busL, busR;   // A bus mixes (B1 goes to the device buffer)
    std::vector<float> dlyL, dlyR;   // loop-back delay line (power-of-two ring)
    uint32_t dlyMask = 0, dlyPos = 0;
    HarmonyHook hook = nullptr;
    void* hookCtx = nullptr;

    std::atomic<int> modeTarget { (int) Mode::Talk };
    std::atomic<float> reverbAmount { 0.3f }, gateThreshold { -45.0f }, mrVolume { 0.8f };
    std::atomic<bool> monVoiceOn { true }, monMrOn { true };
    std::atomic<bool> busActive[kRouteBuses] {}, progBlocked[kRouteBuses] {};
    TripleBuffer<RouteMix> routeIn;
    RouteMix route;   // audio thread: the last table read
    std::atomic<float> monVoiceVol { 0.25f }, monMrVol { 0.25f };
    std::atomic<float> harmTrackVolume { 0.8f }, loopVolume { 0.8f };
    std::atomic<bool> loopActive { false }, loopInTalk { false };
    std::atomic<double> loopDelayMs { 0.0 };
    std::atomic<int> loopDelayNow { 0 };

    // audio-thread state
    float modeGain = 0.0f, thGain = 0.8f;
    // ramped cell levels [src][bus] (voice->B1 was vGain, MR->B1 mrGain, program->B1 loopGain,
    // voice->A1 monVGain, MR->A1 monMGain) and bus masters
    float cg[kRouteSrcs][kRouteBuses] {};
    float bg[kRouteBuses] {};
    float loopSwitch = 1.0f;  // the dip used to change the delay
    int loopDelayCur = 0;
    bool loopWasActive = false;
    float busFade[kRouteBuses] {};     // 0 -> 1 over 0.5 s each time an A bus output starts
    bool busWasActive[kRouteBuses] {};
    float busPreState[kRouteBuses] {}, busPostState[kRouteBuses] {};
    std::atomic<float> busPre[kRouteBuses] {}, busPost[kRouteBuses] {};
    std::atomic<int> busClips[kRouteBuses] {};
    void routeTargets(float (&t)[kRouteSrcs][kRouteBuses], float (&b)[kRouteBuses], bool loopOn, float modeT) const;
    float appliedReverb = -1.0f, appliedGate = 1.0e9f;
    float micPeakState = 0.0f, sendPeakState = 0.0f;

    std::atomic<float> micPeakLevel { 0.0f }, sendPeakLevel { 0.0f }, modeGainNow { 0.0f };
    std::atomic<float> inputGainTarget { 1.0f }, voiceVolTarget { 1.0f };
    float inGain = 1.0f;   // audio thread, ramped
    std::atomic<float> meters[kMeters] {};
    std::atomic<int> clips[kMeters] {};
    float meterState[kMeters] {};
    std::atomic<int> nonFinite { 0 };
};

}  // namespace sm
