#include "core/SingEngine.h"
#include "core/ToneTilt.h"

#include <cmath>

namespace sm {

// Transparent below 0.8; above it bends smoothly so the output never exceeds 1.0.
static inline float safetyClip(float x) noexcept
{
    const float a = std::fabs(x);
    if (!(a > 0.8f)) return x;
    const float y = 0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f);
    return x < 0.0f ? -y : y;
}

RouteMix::RouteMix()
{
    // the default routing (Routing.cpp), so an engine that never saw settings mixes as before
    AppSettings d;
    route::migrateFromLegacy(d);
    for (int src = 0; src < kRouteSrcs; ++src)
        for (int b = 0; b < kRouteBuses; ++b) {
            on[src][b] = route::cellOn(d, src, b);
            gain[src][b] = route::cellGain(d, src, b);
        }
    for (int b = 0; b < kRouteBuses; ++b) bus[b] = 1.0f;
}

SingEngine::SingEngine(bool mrBackgroundThread) : player(mrBackgroundThread)
{
    prepare(48000.0, 512);
}

void SingEngine::prepare(double sampleRate, int maxBlockSize)
{
    if (sampleRate <= 0) sampleRate = 48000.0;
    maxBlock = juce::jmax(16, maxBlockSize);
    sr.store(sampleRate);

    // prepared again while recording (device restarted or changed, maybe at another rate): the
    // recorder closes its files; it never continues across a restart
    if (recTap.armed()) {
        recTap.disarm();
        recTap.interrupted.store(true);
    }
    recTap.noteArmed(false);

    for (auto* v : { &voice, &sing, &revL, &revR, &mrL, &mrR, &busL[0], &busR[0], &busL[1], &busR[1], &busL[2], &busR[2],
                     &hL, &hR, &thL, &thR, &lpL, &lpR,
                     &rcMixL, &rcMixR, &rcVL, &rcVR, &rcRaw, &rcBL, &rcBR, &rawNow, &rawLate, &rawChg, &talkFx, &dipArr, &chArr,
                     &vlA, &vrA, &mgA, &scPre, &scPost, &talkV })
        v->assign((size_t) maxBlock, 0.0f);

    // loop-back delay line: room for 1.5 s (the beat alignment never needs more)
    uint32_t size = 1;
    while (size < (uint32_t) (1.5 * sampleRate)) size <<= 1;
    dlyL.assign(size, 0.0f);
    dlyR.assign(size, 0.0f);
    dlyMask = size - 1;
    dlyPos = 0;
    loopDelayCur = 0;
    loopDelayNow.store(0);
    loopSwitch = 1.0f;
    loopWasActive = false;
    // the capture side delivers ~10 ms packets: after each pull keep one packet (+ jitter room) in hand.
    // Total FIFO delay = this + one pull, ~25 ms at 480-sample blocks (less than mic input + processing)
    lpFifo.configure(loopCaptureRate, sampleRate, juce::jmax(maxBlock, 480) + 256);

    gate.prepare(sampleRate, maxBlock);
    corrector.prepare(sampleRate, maxBlock);
    harm.prepare(sampleRate, maxBlock);
    changer.prepare(sampleRate, maxBlock);
    colorTalk.prepare(sampleRate, maxBlock);
    colorL.prepare(sampleRate, maxBlock);
    colorR.prepare(sampleRate, maxBlock);
    toneTalk.prepare(sampleRate, maxBlock, 1);
    toneSing.prepare(sampleRate, maxBlock, 2);
    {   // raw microphone delay: the longer processing latency (+ one block of room)
        uint32_t rs = 1;
        while (rs < (uint32_t) (juce::jmax(corrector.latencySamples(), changer.latencySamples()) + maxBlock + 1)) rs <<= 1;
        rawDly.assign(rs, 0.0f);
        rawMask = rs - 1;
        rawPos = 0;
    }
    juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) maxBlock, 2 };
    reverb.prepare(spec);
    reverb.reset();
    appliedReverb = -1.0f;
    appliedGate = 1.0e9f;
    player.setOutputRate(sampleRate);

    // voice parameters: the latest settings at once (nothing is playing yet)
    VoiceSetup nv;
    if (voiceIn.read(nv)) { pending = nv; hasPending = true; }
    if (hasPending) { applied = pending; hasPending = false; }
    applyVoice(applied, true);
    fadeStage = 0;
    fadeHold = 0;
    dipGain = 1.0f;
    chGain = applied.changer ? 1.0f : 0.0f;

    inGain = inputGainTarget.load();
    for (int m = 0; m < kMeters; ++m) meterState[m] = 0.0f;
    modeGain = modeTarget.load() == (int) Mode::Sing ? 1.0f : 0.0f;
    thGain = harmTrackVolume.load();
    {   // every level at its target at once (nothing is playing yet); the program's sound comes up
        // when the capture starts, as before
        routeIn.read(route);   // the latest table, if one came
        float t[kRouteSrcs][kRouteBuses], b[kRouteBuses];
        routeTargets(t, b, false, modeGain);
        for (int src = 0; src < kRouteSrcs; ++src)
            for (int k = 0; k < kRouteBuses; ++k) cg[src][k] = t[src][k];
        // the old send ignored its on switch here: voice / MR at their volume (identical while on)
        for (int k = 0; k < kRouteBuses; ++k) {
            bg[k] = b[k];
            busWasActive[k] = false;   // an A bus fades in again after a restart
            busFade[k] = 0.0f;
            busPreState[k] = busPostState[k] = 0.0f;
        }
    }
}

// the level each cell and bus master is heading for, this block
void SingEngine::routeTargets(float (&t)[kRouteSrcs][kRouteBuses], float (&b)[kRouteBuses], bool loopOn, float modeT) const
{
    const float progFactor = loopInTalk.load() ? 1.0f : modeT;   // "노래 때만": in talk mode only when asked
    for (int src = 0; src < kRouteSrcs; ++src)
        for (int k = 0; k < kRouteBuses; ++k) t[src][k] = route.on[src][k] ? route.gain[src][k] : 0.0f;
    // cells stored under the old keys: their atomics hold the level (and the A1 switches)
    t[SrcVoice][BusB1] = route.on[SrcVoice][BusB1] ? voiceVolTarget.load() : 0.0f;
    t[SrcMr][BusB1] = route.on[SrcMr][BusB1] ? mrVolume.load() : 0.0f;
    t[SrcVoice][BusA1] = monVoiceOn.load() ? monVoiceVol.load() : 0.0f;
    t[SrcMr][BusA1] = monMrOn.load() ? monMrVol.load() : 0.0f;
    const float loopVol = loopVolume.load();
    for (int k = 0; k < kRouteBuses; ++k) {
        const float g = k == BusB1 ? loopVol : t[SrcProg][k];
        t[SrcProg][k] = (loopOn && route.on[SrcProg][k] && !progBlocked[k].load()) ? g * progFactor : 0.0f;
        b[k] = route.bus[k];
    }
}

void SingEngine::setRouting(const AppSettings& s)
{
    RouteMix m;
    for (int src = 0; src < kRouteSrcs; ++src)
        for (int k = 0; k < kRouteBuses; ++k) {
            m.on[src][k] = route::cellOn(s, src, k);
            m.gain[src][k] = route::cellGain(s, src, k);
        }
    for (int k = 0; k < kRouteBuses; ++k) m.bus[k] = route::busMute(s, k) ? 0.0f : route::busGain(s, k);
    routeIn.write(m);
}

void SingEngine::setMode(Mode m)
{
    modeTarget.store((int) m);
    if (m == Mode::Talk) player.pause();  // MR fades out with the switch
}

void SingEngine::setTune(const singdsp::TuneParams& p)
{
    corrector.setParams(p);  // contract: lock-free, any thread
}

static singdsp::HarmonyParams harmonyFor(bool on, const singdsp::TuneParams& t, const std::array<singdsp::HarmonyVoice, 2>& voices)
{
    singdsp::HarmonyParams hp;
    hp.enabled = on;
    hp.key = t.key;
    hp.scale = t.scale;           // the harmony follows the auto-tune key and scale (the original key:
    hp.transpose = t.transpose;   // the steps are found there, then moved like the lead - never move the key too)
    hp.voices = voices;
    hp.detuneHz = t.detuneHz;
    hp.voice = t.voice;
    hp.tracking = t.tracking;
    return hp;
}

void SingEngine::setHarmony(bool on, const singdsp::TuneParams& t, const std::array<singdsp::HarmonyVoice, 2>& voices)
{
    harm.setParams(harmonyFor(on, t, voices));   // contract: lock-free, any thread
}

// settings -> the voice path's parameters (any one writer thread), handed to the audio thread
void SingEngine::publishVoice(const AppSettings& s)
{
    const auto vc = resolveVoiceChange(s);
    VoiceSetup v;
    v.sing = singTuneFor(s.tune, vc);
    v.talk = talkTuneFor(s.tune, vc);
    v.harmony = harmonyFor(s.harmony, v.sing, s.harmonyVoices);   // the voices move with the preset too
    v.color = vc.on ? vc.color : singdsp::ColorParams {};
    v.changer = vc.on;
    v.preset = vc.preset;
    v.semitones = vc.semitones;
    v.formant = vc.formant;
    v.snap = vc.snap;
    v.lockNote = vc.lockNote;
    changerWanted.store(vc.on);
    voiceIn.write(v);
}

// audio thread (or prepare): parameters go to the processors (all lock-free per the contract).
// fresh = after a fade: clear the changer's and the colours' state (old echo tails etc.)
void SingEngine::applyVoice(const VoiceSetup& v, bool fresh)
{
    corrector.setParams(v.sing);
    harm.setParams(v.harmony);
    if (!v.changer) return;
    changer.setParams(v.talk);
    for (auto* c : { &colorTalk, &colorL, &colorR }) {
        c->setParams(v.color);
        if (fresh) c->reset();
    }
    if (fresh) changer.reset();
}

void SingEngine::setMonitorMix(bool voiceOn, float voiceVol, bool mrOn, float mrVol)
{
    monVoiceOn.store(voiceOn);
    monVoiceVol.store(juce::jlimit(0.0f, 1.0f, voiceVol));
    monMrOn.store(mrOn);
    monMrVol.store(juce::jlimit(0.0f, 1.0f, mrVol));
}

void SingEngine::applySettings(const AppSettings& s)
{
    publishVoice(s);   // auto-tune, harmony and the voice changer, applied on the audio thread
    setReverb(s.reverb);
    setGateThreshold(s.gateThresholdDb);
    setMrVolume(s.mrVolume);
    setInputGainDb(s.micGainDb);
    setVoiceVolumeDb(s.voiceVolumeDb);
    setHarmonyTrackVolume(s.harmonyTrackVolume);
    setLoopMix(s.loopVolume, s.loopInTalk);
    setMonitorMix(s.monitorVoiceOn, s.monitorVoiceVolume, s.monitorMrOn, s.monitorMrVolume);
    setRouting(s);
    {   // own bands + the handle; lock-free, glides on the audio thread
        const auto tp = effectiveTone(s.tone, s.toneTilt);
        toneTalk.setParams(tp);
        toneSing.setParams(tp);
    }
}

void SingEngine::processBlock(const float* mic, float* outL, float* outR, int n, double t)
{
    int done = 0;
    while (done < n) {
        const int k = juce::jmin(maxBlock, n - done);
        processChunk(mic != nullptr ? mic + done : nullptr, outL + done, outR != nullptr ? outR + done : nullptr, k,
                     t + (double) done / sr.load());
        done += k;
    }
}

static inline float rampTo(float cur, float target, float step)
{
    return target > cur ? juce::jmin(target, cur + step) : juce::jmax(target, cur - step);
}

void SingEngine::processChunk(const float* mic, float* outL, float* outR, int n, double t)
{
    const double rate = sr.load();

    // ---- apply parameters that are not lock-free on their own (done here, on the audio thread)
    const float thr = gateThreshold.load();
    if (thr != appliedGate) {
        singdsp::GateParams gp;
        gp.thresholdDb = thr;
        gate.setParams(gp);
        appliedGate = thr;
    }
    const float rv = reverbAmount.load();
    if (rv != appliedReverb) {
        juce::Reverb::Parameters p;
        p.roomSize = 0.55f + 0.25f * rv;
        p.damping = 0.5f;
        p.wetLevel = 0.30f * rv;  // JUCE scales wet by 3 internally
        p.dryLevel = 0.5f * (1.0f - 0.35f * rv);  // JUCE scales dry by 2: at 0 % the lead keeps its level
        p.width = 1.0f;
        p.freezeMode = 0.0f;
        reverb.setParameters(p);
        appliedReverb = rv;
    }

    const bool rec = recTap.armed();
    recTap.noteArmed(rec);

    // ---- voice changer / auto-tune parameters. A change of preset, pitch move or formant mode fades
    // the changed voice out (talk: to the original voice, sing: to silence), applies the new values,
    // waits until they have gone through the processing delay and fades back in: no click.
    {
        VoiceSetup nv;
        if (voiceIn.read(nv)) {
            if (hasPending || nv.needsFade(applied)) {
                pending = nv;
                hasPending = true;
                if (fadeStage != 1 && nv.needsFade(applied)) fadeStage = 1;
            } else {
                applied = nv;
                applyVoice(applied, false);   // throat, colour, key, retune ...: the processors smooth these
            }
        }
    }
    const float vFadeStep = (float) (1.0 / (0.040 * rate));   // the same 40 ms as the mode crossfade
    bool applyAtEnd = false;
    for (int i = 0; i < n; ++i) {
        const float chT = applied.changer ? 1.0f : 0.0f;
        if (fadeStage == 1) {
            dipGain = juce::jmax(0.0f, dipGain - vFadeStep);
            chGain = juce::jmax(0.0f, chGain - vFadeStep);
            if (dipGain <= 0.0f && chGain <= 0.0f && !applyAtEnd) {
                applyAtEnd = true;   // after this block's processing
                fadeStage = 2;
                fadeHold = juce::jmax(corrector.latencySamples(), changer.latencySamples()) + maxBlock;
            }
        } else if (fadeStage == 2) {
            if (--fadeHold <= 0) fadeStage = 3;
        } else {
            dipGain = juce::jmin(1.0f, dipGain + vFadeStep);
            chGain = rampTo(chGain, chT, vFadeStep);
            if (fadeStage == 3 && dipGain >= 1.0f && chGain == chT) fadeStage = 0;
        }
        dipArr[(size_t) i] = dipGain;
        chArr[(size_t) i] = chGain;
    }
    const bool chRun = applied.changer;   // the talk changer runs only while a preset is chosen

    // ---- input (the raw copy for recording is kept as is and held back by the processing latency;
    // the mix below blends the two with the mode crossfade, so it lines up with the voice in both modes)
    float peak = 0.0f;
    const uint32_t rawLat = (uint32_t) juce::jlimit(0, (int) rawMask, corrector.latencySamples());
    const uint32_t rawChgLat = (uint32_t) juce::jlimit(0, (int) rawMask, changer.latencySamples());
    const float inT = inputGainTarget.load();
    const float gStep = (float) (1.0 / (0.020 * rate));   // 20 ms from 0 to 1: no click on a jump
    for (int i = 0; i < n; ++i) {
        float x = mic != nullptr ? mic[i] : 0.0f;
        if (!std::isfinite(x)) { x = 0.0f; nonFinite.fetch_add(1, std::memory_order_relaxed); }
        inGain = rampTo(inGain, inT, gStep);
        x *= inGain;
        voice[(size_t) i] = x;
        peak = juce::jmax(peak, std::fabs(x));
        rawDly[rawPos] = x;
        rawNow[(size_t) i] = x;
        rawLate[(size_t) i] = rawDly[(rawPos - rawLat) & rawMask];
        rawChg[(size_t) i] = rawDly[(rawPos - rawChgLat) & rawMask];
        rawPos = (rawPos + 1) & rawMask;
    }

    if (micTapBuf.wanted.load(std::memory_order_relaxed)) {   // 목소리 맞추기 listens (memory only)
        const float* src[1] = { voice.data() };
        micTapBuf.push(src, n);
    }

    gate.process(voice.data(), n);

    // ---- 목소리 톤 runs after the tuning / voice changer (they track the voice as it comes in, so
    // they hear it untouched) and before the reverb: below in each path. The spectrum view shows the
    // mode that is chosen.
    const bool scopeOn = scope.wanted.load(std::memory_order_relaxed);
    const bool singShown = modeTarget.load() == (int) Mode::Sing;

    // ---- sing path (always running so a switch never starts from cold state)
    //   lead (mono, centre) + harmony voices (stereo, same delay as the lead) -> reverb
    std::copy(voice.begin(), voice.begin() + n, sing.begin());
    if (hook != nullptr) hook(hookCtx, voice.data(), hL.data(), hR.data(), n);
    else harm.process(voice.data(), hL.data(), hR.data(), n);
    corrector.process(sing.data(), n);
    for (int i = 0; i < n; ++i) {
        const float lead = sing[(size_t) i];
        revL[(size_t) i] = lead + hL[(size_t) i];
        revR[(size_t) i] = lead + hR[(size_t) i];
    }
    if (chRun && !applied.color.bypass) {   // voice changer colour on lead + harmony (same on both sides)
        colorL.process(revL.data(), n);
        colorR.process(revR.data(), n);
    }
    for (int i = 0; i < n; ++i) {   // 1.0 except while a voice change fades
        revL[(size_t) i] *= dipArr[(size_t) i];
        revR[(size_t) i] *= dipArr[(size_t) i];
    }
    {   // 목소리 톤 on lead + harmony voices, then the reverb
        if (scopeOn && singShown)
            for (int i = 0; i < n; ++i) scPre[(size_t) i] = 0.5f * (revL[(size_t) i] + revR[(size_t) i]);
        float* chans[2] = { revL.data(), revR.data() };
        toneSing.process(chans, 2, n);
        if (singShown) toneLevel.store(toneSing.levelCorrectionDb(), std::memory_order_relaxed);
        if (scopeOn && singShown) {
            for (int i = 0; i < n; ++i) scPost[(size_t) i] = 0.5f * (revL[(size_t) i] + revR[(size_t) i]);
            const float* src[2] = { scPre.data(), scPost.data() };
            scope.push(src, n);
        }
        juce::dsp::AudioBlock<float> block(chans, 2, (size_t) n);
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        reverb.process(ctx);
    }

    // ---- talk path voice changer: PitchCorrector (snap off) -> VoiceColor, mixed against the original
    if (chRun) {
        std::copy(voice.begin(), voice.begin() + n, talkFx.begin());
        changer.process(talkFx.data(), n);
        if (!applied.color.bypass) colorTalk.process(talkFx.data(), n);
    }
    // the talk voice (as is, or blended with the changer), then 목소리 톤
    for (int i = 0; i < n; ++i) {
        const float ch = chArr[(size_t) i];
        talkV[(size_t) i] = chRun ? voice[(size_t) i] * (1.0f - ch) + talkFx[(size_t) i] * ch : voice[(size_t) i];
    }
    {
        if (scopeOn && !singShown) std::copy(talkV.begin(), talkV.begin() + n, scPre.begin());
        float* chans[1] = { talkV.data() };
        toneTalk.process(chans, 1, n);
        if (!singShown) toneLevel.store(toneTalk.levelCorrectionDb(), std::memory_order_relaxed);
        if (scopeOn && !singShown) {
            const float* src[2] = { scPre.data(), talkV.data() };
            scope.push(src, n);
        }
    }

    // ---- MR + the song's harmony track (sample-locked inside the player)
    player.read(mrL.data(), mrR.data(), n, thL.data(), thR.data());

    // ---- other program's sound: FIFO (clock bridge) -> delay line (beat alignment)
    const bool loopOn = loopActive.load();
    if (loopOn && !loopWasActive) {
        for (int k = 0; k < kRouteBuses; ++k) cg[SrcProg][k] = 0.0f;
        loopSwitch = 0.0f;
    }
    loopWasActive = loopOn;
    if (loopOn) {
        lpFifo.pull(lpL.data(), lpR.data(), n);
    } else {
        std::fill(lpL.begin(), lpL.begin() + n, 0.0f);
        std::fill(lpR.begin(), lpR.begin() + n, 0.0f);
    }
    const int wantDelay = juce::jlimit(0, (int) dlyMask - maxBlock,
                                       (int) std::lround(loopDelayMs.load() * 0.001 * rate) - loopFifoFrames());

    // ---- mix
    const float modeStep = (float) (1.0 / (0.040 * rate));   // 40 ms crossfade
    const float gainStep = (float) (1.0 / (0.020 * rate));   // 20 ms volume smoothing
    const float dipStep = (float) (1.0 / (0.005 * rate));    // 5 ms dip when the delay changes
    const float modeT = modeTarget.load() == (int) Mode::Sing ? 1.0f : 0.0f;
    const float thT = harmTrackVolume.load();
    routeIn.read(route);   // lock-free, no allocation (a plain copy of the newest table, if any)
    float tgt[kRouteSrcs][kRouteBuses], btgt[kRouteBuses];
    routeTargets(tgt, btgt, loopOn, modeT);
    // A buses that pull right now (B1 is this device: always)
    bool aOn[kRouteBuses] {};
    for (int k = 0; k < kRouteBuses; ++k) {
        if (k == BusB1) continue;
        aOn[k] = busActive[k].load();
        if (aOn[k] && !busWasActive[k]) busFade[k] = 0.0f;   // just started: come up from silence
        busWasActive[k] = aOn[k];
    }
    const float fadeStep = (float) (1.0 / (0.5 * rate));

    float sendPeak = 0.0f;
    float pkVoice = 0.0f, pkMr = 0.0f, pkSend = 0.0f;
    float pkPre[kRouteBuses] {}, pkPost[kRouteBuses] {};
    // ---- the voice line (talk / sing crossfade; 목소리 톤 is already in both paths)
    for (int i = 0; i < n; ++i) {
        modeGain = rampTo(modeGain, modeT, modeStep);
        mgA[(size_t) i] = modeGain;
        const float talk = talkV[(size_t) i];
        vlA[(size_t) i] = talk * (1.0f - modeGain) + revL[(size_t) i] * modeGain;
        vrA[(size_t) i] = talk * (1.0f - modeGain) + revR[(size_t) i] * modeGain;
    }
    for (int i = 0; i < n; ++i) {
        const float modeGainNowI = mgA[(size_t) i];
        thGain = rampTo(thGain, thT, gainStep);
        for (int src = 0; src < kRouteSrcs; ++src)
            for (int k = 0; k < kRouteBuses; ++k) cg[src][k] = rampTo(cg[src][k], tgt[src][k], gainStep);
        for (int k = 0; k < kRouteBuses; ++k) bg[k] = rampTo(bg[k], btgt[k], gainStep);

        // delay line: write, then read loopDelayCur samples back (0 = no extra delay)
        dlyL[dlyPos] = lpL[(size_t) i];
        dlyR[dlyPos] = lpR[(size_t) i];
        if (wantDelay != loopDelayCur) {     // dip to silence, jump, come back (no click)
            loopSwitch = juce::jmax(0.0f, loopSwitch - dipStep);
            if (loopSwitch <= 0.0f) loopDelayCur = wantDelay;
        } else {
            loopSwitch = juce::jmin(1.0f, loopSwitch + dipStep);
        }
        const uint32_t rd = (dlyPos - (uint32_t) loopDelayCur) & dlyMask;
        const float pl = dlyL[rd] * cg[SrcProg][BusB1] * loopSwitch;
        const float pr = dlyR[rd] * cg[SrcProg][BusB1] * loopSwitch;
        dlyPos = (dlyPos + 1) & dlyMask;

        const float ch = chArr[(size_t) i];
        const float vl = vlA[(size_t) i];
        const float vr = vrA[(size_t) i];
        const float htl = thL[(size_t) i] * thGain, htr = thR[(size_t) i] * thGain;   // the harmony track at its own fader
        // B1. With the harmony track cell at 1.0 and the master at 1.0 this is exactly the old send:
        // x * 1.0f == x, and the additions keep their old order
        const float sl = mrL[(size_t) i] * cg[SrcMr][BusB1] + htl * cg[SrcHarm][BusB1];
        const float sr2 = mrR[(size_t) i] * cg[SrcMr][BusB1] + htr * cg[SrcHarm][BusB1];
        const float vsl = vl * cg[SrcVoice][BusB1], vsr = vr * cg[SrcVoice][BusB1];   // the voice as sent
        const float preL = vsl + sl + pl, preR = vsr + sr2 + pr;
        const float rawL = preL * bg[BusB1], rawR = preR * bg[BusB1];
        pkVoice = juce::jmax(pkVoice, std::fabs(vsl), std::fabs(vsr));
        pkMr = juce::jmax(pkMr, std::fabs(sl), std::fabs(sr2));
        pkSend = juce::jmax(pkSend, std::fabs(rawL), std::fabs(rawR));
        pkPre[BusB1] = juce::jmax(pkPre[BusB1], std::fabs(preL), std::fabs(preR));

        float l = safetyClip(rawL);
        float r = safetyClip(rawR);
        if (!std::isfinite(l)) { l = 0.0f; nonFinite.fetch_add(1, std::memory_order_relaxed); }
        if (!std::isfinite(r)) { r = 0.0f; nonFinite.fetch_add(1, std::memory_order_relaxed); }
        outL[i] = l;
        if (outR != nullptr) outR[i] = r;
        rcMixL[(size_t) i] = l;
        rcMixR[(size_t) i] = r;
        rcVL[(size_t) i] = vsl;
        rcVR[(size_t) i] = vsr;
        // raw microphone with the voice path's delay: talk 0, sing the latency, same crossfade
        const float rawTalk = chRun ? rawNow[(size_t) i] * (1.0f - ch) + rawChg[(size_t) i] * ch : rawNow[(size_t) i];
        rcRaw[(size_t) i] = rawTalk * (1.0f - modeGainNowI) + rawLate[(size_t) i] * modeGainNowI;
        rcBL[(size_t) i] = sl + pl;
        rcBR[(size_t) i] = sr2 + pr;

        // A buses: the program's sound without the beat-alignment delay (that delay is for the far end)
        for (int k = 0; k < kRouteBuses; ++k) {
            if (!aOn[k]) continue;
            busFade[k] = juce::jmin(1.0f, busFade[k] + fadeStep);
            const float al = vl * cg[SrcVoice][k] + (mrL[(size_t) i] * cg[SrcMr][k] + htl * cg[SrcHarm][k]) + lpL[(size_t) i] * cg[SrcProg][k];
            const float ar = vr * cg[SrcVoice][k] + (mrR[(size_t) i] * cg[SrcMr][k] + htr * cg[SrcHarm][k]) + lpR[(size_t) i] * cg[SrcProg][k];
            const float ol = al * bg[k], orr = ar * bg[k];
            pkPre[k] = juce::jmax(pkPre[k], std::fabs(al), std::fabs(ar));
            pkPost[k] = juce::jmax(pkPost[k], std::fabs(ol), std::fabs(orr));
            const float a = safetyClip(ol * busFade[k]);
            const float b = safetyClip(orr * busFade[k]);
            busL[(size_t) k][(size_t) i] = std::isfinite(a) ? a : 0.0f;
            busR[(size_t) k][(size_t) i] = std::isfinite(b) ? b : 0.0f;
        }
    }
    pkPost[BusB1] = pkSend;
    loopDelayNow.store(loopDelayCur, std::memory_order_relaxed);

    if (rec) {   // lock-free; a full FIFO drops this block and counts it (never waits)
        const float* chans[RecordTap::kChannels] = { rcMixL.data(), rcMixR.data(), rcVL.data(), rcVR.data(),
                                                     rcRaw.data(), rcBL.data(), rcBR.data() };
        recTap.push(chans, n);
    }

    latProbe.emit(outL, outR, n, rate, t);

    for (int i = 0; i < n; ++i) {
        sendPeak = juce::jmax(sendPeak, std::fabs(outL[i]));
        if (outR != nullptr) sendPeak = juce::jmax(sendPeak, std::fabs(outR[i]));
    }

    for (int k = 0; k < kRouteBuses; ++k)
        if (aOn[k]) bridges[(size_t) k].push(busL[(size_t) k].data(), busR[(size_t) k].data(), n, t);

    if (applyAtEnd) {   // bottom of a voice fade: the new parameters, fresh state
        if (hasPending) { applied = pending; hasPending = false; }
        applyVoice(applied, true);
    }

    // ---- meters: peak hold with ~300 ms decay
    const float decay = (float) std::exp(-(double) n / (0.3 * rate));
    micPeakState = juce::jmax(peak, micPeakState * decay);
    sendPeakState = juce::jmax(sendPeak, sendPeakState * decay);
    micPeakLevel.store(micPeakState, std::memory_order_relaxed);
    const float pk[kMeters] = { peak, pkVoice, pkMr, pkSend };
    for (int m = 0; m < kMeters; ++m) {
        meterState[m] = juce::jmax(pk[m], meterState[m] * decay);
        meters[m].store(meterState[m], std::memory_order_relaxed);
        if (pk[m] >= 0.999f) clips[m].fetch_add(1, std::memory_order_relaxed);   // reached 0 dBFS
    }
    sendPeakLevel.store(sendPeakState, std::memory_order_relaxed);
    for (int k = 0; k < kRouteBuses; ++k) {
        if (k != BusB1 && !aOn[k]) { pkPre[k] = pkPost[k] = 0.0f; }
        busPreState[k] = juce::jmax(pkPre[k], busPreState[k] * decay);
        busPostState[k] = juce::jmax(pkPost[k], busPostState[k] * decay);
        busPre[k].store(busPreState[k], std::memory_order_relaxed);
        busPost[k].store(busPostState[k], std::memory_order_relaxed);
        if (pkPost[k] >= 0.999f) busClips[k].fetch_add(1, std::memory_order_relaxed);
    }
    modeGainNow.store(modeGain, std::memory_order_relaxed);
}

}  // namespace sm
