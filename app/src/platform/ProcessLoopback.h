// ProcessLoopback.h - captures the sound of ONE program (and its child processes) with the
// WASAPI process loop-back (Windows 10 2004+ / 11). Never the whole mix: a Discord friend's
// voice or other programs are not in it.
#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <functional>
#include <vector>

namespace sm::win {

struct AudioApp {
    juce::uint32 pid = 0;       // top-most process of that program (its process tree is captured)
    juce::String exe;           // "chrome.exe"
    juce::String name;          // "Google Chrome" (file description) or the exe name
    bool playing = false;       // has an active audio session right now
};

// Programs that have an audio session on any playback device, one entry per program.
// SingMode itself and Discord are left out (their sound must never be sent back).
std::vector<AudioApp> listAudioApps();
// Find a program again by its exe name (after it was restarted). 0 = not running.
juce::uint32 findAppPid(const juce::String& exe);
bool isExcludedApp(const juce::String& exe);   // SingMode / Discord

class ProcessLoopback : private juce::Thread {
public:
    // called on the capture thread with 48 kHz float stereo; must be real-time safe
    using Sink = std::function<void(const float* left, const float* right, int frames)>;
    static constexpr int sampleRate = 48000;

    ProcessLoopback();
    ~ProcessLoopback() override;

    void start(juce::uint32 pid, Sink sink);   // returns at once; activation runs on the thread
    void stop();

    enum class State { Off, Starting, Running, Ended, Failed };
    State state() const { return (State) st.load(); }
    juce::String error() const;
    juce::uint32 pid() const { return targetPid; }
    juce::int64 framesCaptured() const { return frames.load(); }
    int discontinuities() const { return glitches.load(); }
    int packets() const { return packetCount.load(); }
    double secondsSinceSound() const;          // time since the last packet that was not silent

private:
    void run() override;
    void fail(const juce::String& e);

    Sink sink;
    juce::uint32 targetPid = 0;
    std::atomic<int> st { (int) State::Off };
    std::atomic<juce::int64> frames { 0 };
    std::atomic<int> glitches { 0 }, packetCount { 0 };
    std::atomic<double> lastSound { 0.0 };
    juce::CriticalSection errLock;
    juce::String err;
    std::vector<float> bufL, bufR;
};

}  // namespace sm::win
