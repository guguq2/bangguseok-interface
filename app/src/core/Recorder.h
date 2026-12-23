// Recorder.h - recording what goes out (home recording).
//   RecordTap : lives in the engine. The audio thread pushes 7 channels per frame into a
//               lock-free FIFO (no allocation, no lock, no file I/O). When the FIFO is full the
//               whole block is dropped (all channels together, so the files stay the same
//               length) and counted.
//   Recorder  : a background thread pops the FIFO and writes the WAV files:
//               믹스.wav (what is sent, stereo), and with "따로도 저장" 목소리.wav (processed voice,
//               stereo), 생목소리.wav (mono, after the mic sensitivity, before gate and correction,
//               delayed like the voice: 0 in talk mode, the processing latency in sing mode), 반주.wav (MR + harmony track + other program, stereo). 24-bit, device rate.
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <functional>
#include <vector>

namespace sm {

class RecordTap {
public:
    enum Channel { MixL, MixR, VoiceL, VoiceR, Raw, BackL, BackR, kChannels };
    static constexpr int kDefaultFrames = 1 << 18;   // ~5.5 s at 48 kHz

    RecordTap() { setCapacity(kDefaultFrames); }

    // not real-time, only while not armed
    void setCapacity(int frames)
    {
        jassert(!armed());
        fifo.setTotalSize(juce::jmax(64, frames));
        data.assign((size_t) fifo.getTotalSize() * kChannels, 0.0f);
    }
    int capacity() const { return fifo.getTotalSize() - 1; }

    // ---- message / writer thread
    void arm()
    {
        fifo.reset();
        dropped.store(0);
        dropEvents.store(0);
        framesSeen.store(0);
        lastDropped = false;
        interrupted.store(false);
        want.store(true, std::memory_order_release);
    }
    void disarm() { want.store(false, std::memory_order_release); }
    bool armed() const { return want.load(std::memory_order_acquire); }
    // the audio thread's last view of armed(): false = it will not push any more
    bool audioSeesArmed() const { return seen.load(std::memory_order_acquire); }

    // writer: up to maxFrames frames, de-interleaved into dst[kChannels]
    int pop(float* const* dst, int maxFrames)
    {
        int s1, n1, s2, n2;
        fifo.prepareToRead(maxFrames, s1, n1, s2, n2);
        int o = 0;
        for (int part = 0; part < 2; ++part) {
            const int start = part == 0 ? s1 : s2, num = part == 0 ? n1 : n2;
            for (int i = 0; i < num; ++i, ++o) {
                const float* f = &data[(size_t) (start + i) * kChannels];
                for (int c = 0; c < kChannels; ++c) dst[c][o] = f[c];
            }
        }
        fifo.finishedRead(n1 + n2);
        return n1 + n2;
    }
    int queued() const { return fifo.getNumReady(); }

    juce::int64 droppedFrames() const { return dropped.load(); }
    int dropEventCount() const { return dropEvents.load(); }
    juce::int64 totalFrames() const { return framesSeen.load(); }   // pushed + dropped since arm()

    // set by the engine when it is prepared again (device restarted / changed) while armed
    std::atomic<bool> interrupted { false };

    // ---- audio thread
    void noteArmed(bool a) { seen.store(a, std::memory_order_release); }
    void push(const float* const* ch, int n)
    {
        if (fifo.getFreeSpace() < n) {   // the writer is behind: drop this block, never wait
            dropped.fetch_add(n, std::memory_order_relaxed);
            if (!lastDropped) dropEvents.fetch_add(1, std::memory_order_relaxed);
            lastDropped = true;
            framesSeen.fetch_add(n, std::memory_order_relaxed);
            return;
        }
        lastDropped = false;
        int s1, n1, s2, n2;
        fifo.prepareToWrite(n, s1, n1, s2, n2);
        int o = 0;
        for (int part = 0; part < 2; ++part) {
            const int start = part == 0 ? s1 : s2, num = part == 0 ? n1 : n2;
            for (int i = 0; i < num; ++i, ++o) {
                float* f = &data[(size_t) (start + i) * kChannels];
                for (int c = 0; c < kChannels; ++c) f[c] = ch[c][o];
            }
        }
        fifo.finishedWrite(n1 + n2);
        framesSeen.fetch_add(n, std::memory_order_relaxed);
    }

private:
    juce::AbstractFifo fifo { 64 };
    std::vector<float> data;
    std::atomic<bool> want { false }, seen { false };
    std::atomic<juce::int64> dropped { 0 }, framesSeen { 0 };
    std::atomic<int> dropEvents { 0 };
    bool lastDropped = false;   // audio thread
};

class Recorder : private juce::Thread {
public:
    explicit Recorder(RecordTap& tap);
    ~Recorder() override;

    // 음악\방구석오인페 녹음; when the Music folder is inside OneDrive (it would upload every take):
    // <user folder>\방구석오인페 녹음. Use the old folder if only it exists.
    // A folder the user picked in the settings always wins (Controller).
    static juce::File defaultFolder();
    static juce::File defaultFolderFor(const juce::File& music, const juce::File& home, const juce::StringArray& oneDriveRoots);
    static juce::String cleanName(const juce::String& s);      // safe for a folder name
    static juce::String folderName(juce::Time t, const juce::String& songName);
    static constexpr juce::int64 kMinFreeBytes = 500LL * 1024 * 1024;

    // message thread. "" = started, otherwise one line for the screen.
    juce::String start(const juce::File& baseFolder, const juce::String& songName, bool stems, double sampleRate,
                       juce::Time now = juce::Time::getCurrentTime());
    void stop();                     // finishes and closes every file (headers complete)
    bool isRecording() const { return running; }
    // message thread, call often: finishes a recording the writer or the engine stopped
    // (disk full, length limit, write error, device restarted). true = it just finished.
    bool service();

    double seconds() const;          // length so far (or of the last recording)
    juce::File folder() const { return dir; }
    juce::String note() const { return lastNote; }   // why it stopped / what went wrong ("" = fine)
    bool noteIsProblem() const { return problem; }
    int dropEvents() const { return tap.dropEventCount(); }
    juce::int64 droppedFrames() const { return tap.droppedFrames(); }
    juce::int64 framesWritten() const { return written.load(); }
    juce::StringArray fileNames() const;   // of the current / last recording

    // ---- tests
    std::function<juce::int64(const juce::File&)> freeBytes;   // default: free space on that volume
    std::atomic<int> writerStallMs { 0 };                      // pretend a slow disk
    juce::int64 maxFramesForTest = 0;                          // 0 = the real limit
    juce::int64 maxFrames() const;

private:
    void run() override;
    void finish(const juce::String& why, bool isProblem);

    RecordTap& tap;
    bool running = false, stems = true;
    double rate = 48000.0;
    juce::File dir;
    std::unique_ptr<juce::AudioFormatWriter> wMix, wVoice, wRaw, wBack;
    std::atomic<juce::int64> written { 0 };
    std::atomic<int> autoStop { 0 };   // 1 disk low, 2 length limit, 3 write error
    juce::String lastNote;
    bool problem = false;
    double lastSeconds = 0.0;
};

}  // namespace sm
