// AudioIO.h - opens the real devices (WASAPI) directly, without AudioDeviceManager, so a
// lost device is never silently replaced by the system default (which could send the
// voice to the wrong place):
//   main device  : microphone in + B1 send out (usually "CABLE Input"), drives SingEngine
//   A1, A2       : separately clocked outputs (headphones, speakers), each fed from its DriftBridge
//   capture      : opened only while measuring latency (usually "CABLE Output")
// Devices that disappear are closed without crashing and reopened when they come back.
#pragma once

#include "core/SingEngine.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#include <functional>

namespace sm {

struct DeviceStatus {
    bool mainOpen = false;
    bool hasInput = false, hasOutput = false;
    juce::String mainError;
    bool monitorOpen = false;      // = bus A1 (kept for the old callers)
    juce::String monitorError;
    // per bus (B1 = the main device's output)
    bool busOpen[kRouteBuses] {};
    juce::String busError[kRouteBuses];
    juce::String busDeviceUsed[kRouteBuses];   // the device really opened (may be renumbered "2- ...")
    double busRate[kRouteBuses] {};
    int busBuffer[kRouteBuses] {};
    double sampleRate = 0.0;
    int bufferSize = 0;
    int inputLatency = 0, outputLatency = 0;  // samples, as reported by the device
    double monitorRate = 0.0;
    int monitorBuffer = 0;
};

// Timing of the main device callback since it last started (for --devicetest and diagnostics).
struct CallbackStats {
    juce::int64 callbacks = 0;
    float maxCallbackMs = 0.0f;    // longest time spent inside one callback
    float maxIntervalMs = 0.0f;    // longest gap between two callback starts
    int lateCallbacks = 0;         // gaps longer than two buffer periods
    double periodMs = 0.0;         // one buffer period
    int inputXruns = -1;           // WASAPI capture discontinuities (-1 = unknown)
    juce::String typeName;         // WASAPI mode actually used
    int bitDepth = 0, inputChannels = 0, outputChannels = 0;
};

class AudioIO : private juce::Timer, private juce::AudioIODeviceType::Listener {
public:
    explicit AudioIO(SingEngine& engine);
    ~AudioIO() override;

    // ---- device lists
    juce::StringArray deviceTypes() const;
    juce::StringArray inputNames(const juce::String& type = {}) const;
    juce::StringArray outputNames(const juce::String& type = {}) const;
    juce::Array<int> bufferSizes() const;          // of the open main device (or common sizes)
    juce::String findCableOutput() const;          // capture side of VB-Cable, or ""
    juce::String findCableInput() const;           // playback side of VB-Cable, or ""
    juce::String defaultInputName() const;
    void rescan();

    // ---- open / close (message thread)
    juce::String open(const AppSettings& s);       // returns "" on success
    void close();
    DeviceStatus status() const;
    CallbackStats callbackStats() const;

    // ---- latency loop-back
    juce::String startLatencyCapture(const juce::String& captureName);
    void stopLatencyCapture();
    bool isCapturing() const { return captureDev != nullptr; }

    std::function<void()> onStatusChanged;         // devices opened/closed/lost (message thread)

    static bool isCableInput(const juce::String& name);
    static bool isCableOutput(const juce::String& name);
    // send output -> capture input that is a virtual loop (safe for the latency click)
    static bool isLoopbackPair(const juce::String& send, const juce::String& capture);
    // virtual / loop-back devices by name (VB-Cable, Voicemeeter, Steam Streaming, Stereo Mix, Sonar,
    // Voicemod, ... see kVirtualNames in AudioIO.cpp): never picked as the microphone automatically.
    // The settings lists still show them (the user may pick one).
    static bool isVirtualDevice(const juce::String& name);
    // the first real microphone: the Windows default recording device unless it is virtual or hears
    // the send output, else the first real input, else "".
    // Pure (names are passed in) so it can be tested without devices.
    static juce::String chooseMicrophone(const juce::StringArray& inputs, const juce::String& systemDefault,
                                         const juce::String& sendName);
    // first run: `saved` when there is one (never changed); else chooseMicrophone; with no real
    // microphone the Windows default as it is (or the first input), never the device hearing the send
    static juce::String firstRunMicrophone(const juce::String& saved, const juce::StringArray& inputs, const juce::String& systemDefault,
                                           const juce::String& sendName);
    // tests that play sound: a virtual output only (CABLE Input first, then Steam's virtual mic), or ""
    static juce::String chooseTestOutput(const juce::StringArray& outputs);
    // the capture side that hears `send` through a virtual loop, or ""
    static juce::String findLoopCapture(const juce::StringArray& inputs, const juce::String& send);
    // why an A bus must not open its device ("" = it may): the device is chosen on an earlier bus, or
    // the microphone hears it (that would feed the bus back into the voice). Pure, for tests.
    static juce::String busBlockReason(const AppSettings& s, int bus);

private:
    struct MainCallback;
    struct SlaveCallback;
    struct CaptureCallback;

    juce::AudioIODeviceType* typeObject(const juce::String& name = {}) const;
    juce::String openMain();
    juce::String openSlave(int bus);
    void closeMain();
    void closeSlave(int bus);
    void checkSlave(int bus, const juce::StringArray& ins, const juce::StringArray& outs);
    void timerCallback() override;
    void audioDeviceListChanged() override;
    void check();

    SingEngine& engine;
    juce::OwnedArray<juce::AudioIODeviceType> types;
    std::unique_ptr<MainCallback> mainCb;
    std::array<std::unique_ptr<SlaveCallback>, kRouteBuses> slaveCb;   // A buses
    std::unique_ptr<CaptureCallback> capCb;
    std::unique_ptr<juce::AudioIODevice> mainDev, captureDev;
    std::array<std::unique_ptr<juce::AudioIODevice>, kRouteBuses> slaveDev;
    std::array<juce::String, kRouteBuses> slaveName;   // the device name opened for each A bus

    AppSettings want;
    bool wantOpen = false;
    juce::String mainError;
    std::array<juce::String, kRouteBuses> slaveError;
    juce::String lastSignature;
};

}  // namespace sm
