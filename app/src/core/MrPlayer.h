// MrPlayer.h - backing-track (MR) player with an optional second "harmony" track. Files are
// opened, decoded and resampled on a background thread into a lock-free ring of chunks; the
// audio thread only copies samples out of the ring (no locks, no allocation, no file I/O).
// Both tracks are written into the same chunk at the same output position, so they stay
// sample-locked whatever their length or sample rate, also across seeks.
//
// Key shift (곡 키 조절): with a shift other than 0 a second background thread reads the MR and
// then the harmony track block by block through singdsp::MusicShifter (its delay cut off, so the
// result has the file's own timeline and length) into a 16-bit copy in memory. When ready, the
// reader thread swaps the tracks' source at the next produced chunk with a 40 ms equal-power
// crossfade, keeping the position, and lets the old copy go when the fade ends; until then the
// previous sound keeps playing. A newer request cancels a running one (its partial copy is freed).
// Shift 0 plays the files themselves (no MusicShifter at all). Files longer than kMaxShiftSeconds
// are not moved (memory): keyRefused().
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace sm {

class MrPlayer {
public:
    // withThread=false: nothing runs in the background; call service() yourself (offline use).
    explicit MrPlayer(bool withThread = true);
    ~MrPlayer();

    // ---------------------------------------------------- control (message thread)
    // harmonyFile may be empty (MR only). A harmony file that cannot be opened is skipped
    // (hasHarmonyError()) and the MR still plays.
    void load(const juce::File& file, const juce::File& harmonyFile = {});
    void unload();
    void play();
    void pause();
    void stop();                       // pause + back to the start
    void togglePlay() { isPlaying() ? pause() : play(); }
    void seekSeconds(double seconds);

    bool isLoaded() const { return loaded.load(); }
    bool isPlaying() const { return wantPlaying.load(); }
    bool hasError() const { return loadError.load(); }
    bool hasHarmony() const { return harmonyLoaded.load(); }
    bool hasHarmonyError() const { return harmonyError.load(); }
    double positionSeconds() const { return posSec.load(); }
    double lengthSeconds() const { return lenSec.load(); }
    juce::String title() const;
    juce::File file() const;

    // key shift for the loaded files (and the next load), -12 ... +12 semitones
    void setKeyShift(int semitones);
    int keyShiftWanted() const { return keyTarget.load(); }
    int keyShiftPlaying() const { return keyApplied.load(); }   // what is being queued now
    // what is coming out of read() now: while playing it changes ~1.4 s (the queue) after the swap,
    // at the first sample of the moved sound; paused, the queue is refilled at the swap so it changes at once
    int keyShiftHeard() const { return keyHeard.load(); }
    double keyHeardAtSeconds() const { return keyHeardAt.load(); }   // song position where it last changed (-1 = not yet)
    bool keyBusy() const
    {
        const int now = wantPlaying.load() ? keyHeard.load() : keyApplied.load();
        return loaded.load() && now != keyTarget.load() && !keyTooLong.load();
    }
    bool keyRefused() const { return keyTooLong.load(); }   // the file is too long to move: plays in its own key
    static constexpr double kMaxShiftSeconds = 600.0;   // 10 min: stereo 48 kHz float ~230 MB per track
    int keyRendersFinished() const { return keyRenders.load(); }   // tests: moved copies made to the end (not cancelled)

    // whole-buffer key shift (any thread): out gets in's length and timeline (the shifter's delay is
    // cut off, its tail flushed). false = cancelled. Used by the player's thread and by tests.
    static bool shiftBuffer(const juce::AudioBuffer<float>& in, juce::AudioBuffer<float>& out, double sampleRate, int semitones,
                            const std::function<bool()>& cancelled = {});

    // ---------------------------------------------------- audio thread
    void setOutputRate(double sampleRate);  // call from prepare (not from the callback)
    // harmLeft/harmRight may be nullptr (the harmony track is then dropped)
    void read(float* left, float* right, int numFrames, float* harmLeft = nullptr, float* harmRight = nullptr);

    // ---------------------------------------------------- background / offline
    void service();                    // open/seek/decode as much as fits in the ring
    int bufferedChunks() const;
    int underruns() const { return underrunCount.load(); }

    static juce::StringArray supportedWildcards() { return { "*.wav", "*.mp3", "*.flac" }; }

private:
    static constexpr int chunkFrames = 2048;
    static constexpr int numChunks = 32;  // ~1.4 s at 48 kHz

    struct Chunk {
        uint32_t gen = 0;
        int frames = 0;
        bool eof = false;
        double startSec = 0.0;
        int key = 0;                // key shift of the sound from the start of this chunk
        float l[chunkFrames] {};
        float r[chunkFrames] {};
        float hl[chunkFrames] {};   // harmony track (zeros when there is none)
        float hr[chunkFrames] {};
    };

public:
    // a key-shifted copy in memory: stereo, interleaved 16-bit with 6 dB headroom (+-2.0 full scale), so a
    // 10-minute 48 kHz track takes ~110 MB instead of ~230 MB as float
    struct Pcm16 {
        static constexpr float toFloat = 2.0f / 32767.0f;
        std::vector<int16_t> data;
        juce::int64 frames = 0;
        void set(juce::int64 frame, int channel, float v)
        {
            const float q = juce::jlimit(-32767.0f, 32767.0f, std::round(v / toFloat));
            data[(size_t) (frame * 2 + channel)] = (int16_t) q;
        }
    };

private:
    struct Track {
        std::unique_ptr<juce::PositionableAudioSource> source;   // the file, or a key-shifted copy in memory
        std::shared_ptr<const Pcm16> memory;                      // that copy (kept alive while the source reads it)
        std::unique_ptr<juce::ResamplingAudioSource> resampler;
        double rate = 0.0;
        juce::int64 total = 0;
        bool ended = true;
        void reset() { resampler.reset(); source.reset(); memory.reset(); rate = 0.0; total = 0; ended = true; }
    };

    // a finished key shift (render thread -> reader thread)
    struct KeyResult {
        juce::File mr, harm;
        int semitones = 0;
        bool tooLong = false;
        std::shared_ptr<const Pcm16> mrBuf, harmBuf;   // nullptr: the file itself (0 semitones / no file)
        double mrRate = 0.0, harmRate = 0.0;
    };

    class Worker;
    class KeyWorker;
    std::unique_ptr<Worker> worker;
    std::unique_ptr<KeyWorker> keyWorker;

    std::unique_ptr<std::array<Chunk, numChunks>> ring;
    std::atomic<uint32_t> head { 0 }, tail { 0 };  // head: written chunks, tail: consumed chunks

    // requests (UI -> background)
    std::atomic<uint32_t> loadReq { 0 }, seekReq { 0 }, rateReq { 0 };
    std::atomic<double> seekTargetSec { 0.0 }, outRate { 48000.0 };
    juce::CriticalSection pendingLock;  // UI <-> background only
    juce::File pendingFile, pendingHarmony, currentFile, currentHarmony;
    juce::String currentTitle;
    std::unique_ptr<KeyResult> keyReady;     // under pendingLock

    // key shift requests (UI -> render thread)
    std::atomic<int> keyTarget { 0 }, keyApplied { 0 }, keyHeard { 0 };
    std::atomic<double> keyHeardAt { -1.0 };
    std::atomic<bool> keyTooLong { false };
    std::atomic<uint32_t> keyJob { 0 };
    std::atomic<int> keyRenders { 0 };
    uint32_t keyJobSeen = 0;                 // offline (no threads): the job rendered inside service()
    void requestKeyJob();
    void renderKeyJob(uint32_t job, const std::function<bool()>& stop);
    bool takeKeyResult();                    // reader thread: swap to a finished result

    // background-only state
    uint32_t loadSeen = 0, seekSeen = 0, rateSeen = 0, genCounter = 0, curGen = 0;
    juce::AudioFormatManager formats;
    Track mrTrack, harmTrack;
    Track mrOld, harmOld;                    // the sound being faded out after a key swap
    int xfadeLen = 0, xfadeLeft = 0;
    std::array<float, chunkFrames> oldL {}, oldR {}, oldHL {}, oldHR {};
    juce::AudioBuffer<float> scratch { 2, chunkFrames };
    double baseSec = 0.0;
    juce::int64 producedFrames = 0;
    bool streamEnded = true;

    // published by background, followed by audio
    std::atomic<uint32_t> streamGen { 0 };

    // audio-only state
    uint32_t playGen = 0;
    float gain = 0.0f;
    int chunkOffset = 0;

    // shared status
    std::atomic<bool> wantPlaying { false }, loaded { false }, loadError { false }, finished { false };
    std::atomic<bool> harmonyLoaded { false }, harmonyError { false };
    std::atomic<double> posSec { 0.0 }, lenSec { 0.0 };
    std::atomic<int> underrunCount { 0 };

    void rebuildResampler(double startSec);
    bool openTrack(Track& t, const juce::File& f);
    void startTrack(Track& t, double startSec, double rate);
    void readTrack(Track& t, float* l, float* r);
};

}  // namespace sm
