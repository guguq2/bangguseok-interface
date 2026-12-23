// Controller.h - message-thread owner of settings, engine and devices. The windows talk
// to this object only; it broadcasts a change message whenever something visible changes.
#pragma once

#include "core/AudioIO.h"
#include "core/SingEngine.h"
#include "core/Songs.h"
#include "platform/ProcessLoopback.h"
#include "platform/Win32Util.h"

#include <juce_events/juce_events.h>

namespace sm {

struct LatencyInfo {
    bool running = false;
    bool measured = false;     // loop-back measured with the virtual cable
    double loopMs = -1.0;      // app output -> CABLE -> capture
    double inputMs = 0.0;      // input device reported latency
    double processMs = 0.0;    // PitchCorrector::latencySamples
    double totalMs = -1.0;     // mic -> other side, measured or estimated
    juce::String message;      // last error / note
};

struct LoopStatus {
    bool wanted = false;       // a program is chosen
    bool capturing = false;    // its sound is being captured
    juce::String note;         // short status line for the UI
    double autoDelayMs = 0.0;  // microphone input latency + processing
    double appliedMs = 0.0;    // what the engine applies now (auto + offset, FIFO included)
    bool duckingWarning = false;  // Windows ducking (Sound > Communications) is not "do nothing"
};

struct RecordStatus {
    bool recording = false;
    double seconds = 0.0;      // running time, or the length of the last recording
    juce::File folder;         // the current / last recording's folder ("" = none yet)
    juce::String note;         // one line: why it stopped, what went wrong, "끊김 N회"
    bool problem = false;      // note is a warning (shown in yellow)
    int dropEvents = 0;
};

// 소리 길: one output bus as the screen shows it
struct BusStatus {
    juce::String device;          // chosen ("" = none)
    bool open = false;
    juce::String note;            // one line: why it is closed, or a warning
    bool problem = false;         // note is a warning (yellow)
    bool progBlocked = false;     // the captured program listens to this bus: its sound is kept off it
    bool speakerVoice = false;    // a loudspeaker gets the voice (it can ring back into the microphone)
    juce::String hint;            // a gentle note (not a problem), e.g. the program's sound heard twice
    double rate = 0.0;
    int buffer = 0;
    double bridgeMs = 0.0;        // A buses: delay through the clock bridge (target + one pull)
    float ppm = 0.0f;             // A buses: clock correction now
    int dropouts = 0;             // A buses: bridge under-/overflows since the device started
};

// 목소리 맞추기 (automatic tone matching): listens to the microphone for 10 s, in memory only
struct ToneMatchStatus {
    enum class State { Idle, Listening, Done, Failed };
    State state = State::Idle;
    float progress = 0.0f;         // 0 ... 1 while listening
    juce::String note;             // one short line for the panel
    bool hasResult = false;        // result + before are valid (Done)
    singdsp::ToneMatchResult result;
    singdsp::ToneParams before;    // the settings before the match (되돌리기)
    float beforeTilt = 0.0f;
};

class Controller : public juce::ChangeBroadcaster, private juce::Timer {
public:
    // openAudio=false: device names are listed but no device is ever opened (--no-audio, snapshots)
    Controller(bool openAudio, juce::File settingsFile, juce::File songsFile = {});
    ~Controller() override;

    AppSettings& settings() { return s; }
    const AppSettings& settings() const { return s; }
    SingEngine& engine() { return eng; }
    AudioIO* audio() { return io.get(); }
    bool audioEnabled() const { return openAudio; }

    // call after any change to settings(); reopen = devices/buffer changed
    void settingsChanged(bool reopenDevices = false);
    void saveNow();
    // 심플 / 고급 screen: saved and broadcast; the engine is not touched (only what the windows show changes)
    void setAdvancedView(bool advanced);
    bool advancedView() const { return s.advancedView; }

    void setMode(Mode m);
    Mode mode() const { return eng.mode(); }
    void toggleMode() { setMode(mode() == Mode::Sing ? Mode::Talk : Mode::Sing); }

    void openMr(const juce::File& f);   // a single file, no song entry

    // ---- songs (songs.json); songsFile empty = in memory only
    SongLibrary& songs() { return lib; }
    void saveSongs();
    void selectSong(const juce::String& id);   // loads MR + harmony track, applies key/scale
    const Song* currentSong() const { return lib.find(s.currentSongId); }
    void songEdited(const juce::String& id);   // after editing an entry: save, reload if current
    void removeSong(const juce::String& id);
    // 키 조절: clamp to -6 ... +6, save; for the current song the MR/harmony track move right away
    // and the auto-tune/harmony key follows (the song's key wins over a hand-picked one)
    void setSongKeyShift(const juce::String& id, int shift);
    bool keyShiftBusy() const { return keyShiftDemo || eng.mr().keyBusy(); }               // "키 바꾸는 중"
    bool keyShiftRefused() const { return keyRefusedDemo || eng.mr().keyRefused(); }       // too long, plays in its own key
    bool keyShiftDemo = false, keyRefusedDemo = false;   // snapshots: show these states
    // the auto-tune/harmony key follows the key shift that is being heard: while the song plays it waits
    // for the moved sound to come out (the timer calls this every 50 ms); stopped, it follows at once.
    // force: apply the song's key even when the heard shift did not change (song picked / edited)
    void followHeardKey(bool force = false);
    int tunedKeyShift() const { return tunedShift; }   // the shift the auto-tune key was last set for
    juce::String songsNote;                    // e.g. the old file was broken and set aside

    // ---- other program's sound (process loop-back -> send output)
    std::vector<win::AudioApp> audioApps() const { return win::listAudioApps(); }
    void setLoopApp(const juce::String& exe);  // "" = off
    LoopStatus loopStatus() const;

    // devices
    void openDevices();
    DeviceStatus deviceStatus() const;
    std::array<BusStatus, kRouteBuses> busStatus() const;
    bool cableInstalled() const;
    bool devicesMissing() const;          // saved microphone or send output is not plugged in / unknown
    juce::StringArray inputNames() const;
    juce::StringArray outputNames() const;

    // latency
    juce::String startLatencyMeasure();   // "" when started
    LatencyInfo latency() const;

    // ---- recording (what is sent; both modes; works without a send output while the engine runs)
    juce::File recordFolder() const;           // settings folder or Recorder::defaultFolder()
    juce::String startRecording();             // "" = started, otherwise one line
    void stopRecording();
    void toggleRecording() { if (isRecording()) stopRecording(); else startRecording(); }
    bool isRecording() const { return rec.isRecording(); }
    RecordStatus recordStatus() const;
    Recorder& recorder() { return rec; }

    // ---- 목소리 톤 (one EQ for the voice line in both modes; settings().tone / toneTilt)
    void toneChanged() { settingsChanged(); }
    void setToneTilt(float tilt);              // the 중저음 <-> 하이 handle (added on top of the bands' own gains)
    singdsp::ToneParams appliedTone() const;   // what runs: own bands + the handle (ToneTilt.h)
    void resetTone();                          // 처음대로: every band, switch and the handle back to the defaults
    juce::String startToneMatch();             // "" = listening; otherwise why not (one line)
    void cancelToneMatch();
    void undoToneMatch();                      // back to the settings before the last match
    const ToneMatchStatus& toneMatch() const { return match; }
    void setToneMatchDemo(const ToneMatchStatus& st) { match = st; sendChangeMessage(); }   // snapshots
    static constexpr double toneMatchSeconds = 10.0;

    // set by the app shell: the sing / talk keys' problem (opens the settings), and the record
    // key's own line (shown only in the main window's record row)
    juce::String hotkeyProblem, recordKeyProblem;

    // ducking opt-out of our own playback sessions (last attempt)
    int duckingOptOutCount() const { return duckingOptOuts; }
    const juce::String& duckingOptOutLog() const { return duckingLog; }
    void applyDuckingOptOut();
    // tests: use this value instead of reading HKCU UserDuckingPreference (-1 = read the registry again)
    void setDuckingPreferenceForTest(int v)
    {
        duckingOverride = v;
        duckingPref = v >= 0 ? v : win::userDuckingPreference();
        sendChangeMessage();
    }

private:
    void timerCallback() override;
    void finishLatency();
    void loadCurrentTrack();
    void applySongKey(const Song& song, int shift);   // tune key/scale from the song moved by shift
    int tunedShift = 0;
    juce::String loadedMr, loadedHarmony;  // what loadCurrentTrack asked the player for
    bool lastKeyBusy = false, lastKeyRefused = false;
    double autoLoopDelayMs() const;
    void serviceLoop();
    void serviceRouting();   // every 2 s and on every settings change: feedback guard for the program's sound, speaker check
    void serviceToneMatch();
    ToneMatchStatus match;
    singdsp::ToneMatcher matcher;
    std::vector<float> matchBuf;

    AppSettings s;
    juce::File file;
    juce::File songsFile;
    SongLibrary lib;
    win::ProcessLoopback capture;
    std::array<bool, kRouteBuses> progBlock {};
    std::array<int, kRouteBuses> formFactor { -1, -1, -1 };
    std::array<juce::String, kRouteBuses> formFactorOf;
    int loopTicks = 1000;
    juce::String loopNote;
    int duckTicks = -1, duckingOptOuts = 0, duckingPref = 1, duckingOverride = -1;
    juce::String duckingLog;
    SingEngine eng;
    Recorder rec { eng.recordTap() };
    bool recLostNote = false;   // stopped because the main device went away
    juce::String recRefused;    // the last start was refused before anything was made (one line)
    std::unique_ptr<AudioIO> io;
    bool openAudio = false;
    int saveCountdown = -1;
    int latencyTicks = -1;
    juce::String latencyMessage;
};

}  // namespace sm
