// Settings.h - everything the app remembers, stored as JSON in %APPDATA%\SingMode\settings.json
#pragma once

#include "core/Routing.h"

#include <juce_core/juce_core.h>
#include <singdsp/singdsp.h>

#include <array>
#include <map>

namespace sm {

// UTF-8 literal -> juce::String (plain const char* must be ASCII in JUCE)
inline juce::String K(const char* utf8) { return juce::String::fromUTF8(utf8); }

enum class Mode { Talk = 0, Sing = 1 };

struct Hotkey {
    int vk = 0;     // Win32 virtual-key code
    int mods = 0;   // MOD_ALT=1, MOD_CONTROL=2, MOD_SHIFT=4
    bool operator==(const Hotkey& o) const { return vk == o.vk && mods == o.mods; }
    bool operator!=(const Hotkey& o) const { return !(*this == o); }
};

juce::String hotkeyToText(const Hotkey& h);

// the user's "조절" for one voice changer preset
struct VoiceAdjust {
    int pitch = 0;              // semitones on top of the preset, -12 ... +12
    float throatScale = 1.0f;   // 굵기 relative to the preset: 1 = the preset's own, 0.5 (가늘게) ... 2 (굵게);
                                // the throat used = preset throat * this, clipped to 0.5 ... 2.0
    bool operator==(const VoiceAdjust& o) const { return pitch == o.pitch && throatScale == o.throatScale; }
    bool isDefault() const { return pitch == 0 && throatScale == 1.0f; }
};

struct AppSettings {
    // devices
    juce::String deviceType = "Windows Audio";
    juce::String inputName;      // microphone
    juce::String outputName;     // send output (usually "CABLE Input")
    juce::String monitorName;    // second output (headphones); empty = monitor off
    juce::String captureName;    // latency loop-back capture (usually "CABLE Output")
    int bufferSize = 0;          // 0 = what the device decides (shared mode: fixed by Windows)
    double sampleRate = 48000.0;

    // hotkeys
    Hotkey singKey { 0x78, 0 };  // VK_F9
    Hotkey talkKey { 0x79, 0 };  // VK_F10
    Hotkey recordKey { 0x77, 0 }; // VK_F8: recording start / stop

    // recording
    juce::String recordFolder;   // empty = 음악\방구석오인페 녹음 (outside OneDrive, see Recorder::defaultFolder)
    bool recordStems = true;     // also 목소리 / 생목소리 / 반주 next to 믹스

    // voice
    singdsp::TuneParams tune;
    float reverb = 0.30f;        // 0..1
    float micGainDb = 0.0f;      // microphone sensitivity, -24 ... +12 dB (before gate and correction)
    float voiceVolumeDb = 0.0f;  // processed voice into the send mix, -24 ... +6 dB
    float gateThresholdDb = -45.0f;
    bool harmony = false;        // live harmony on/off (sing mode)
    std::array<singdsp::HarmonyVoice, 2> harmonyVoices;  // see AppSettings() for the defaults

    // voice changer (both modes): preset id from VoicePresets ("original" = no change) and the
    // adjustment kept per preset (only presets the user adjusted are stored)
    juce::String voicePreset = "original";
    bool voiceHigh = false;      // "내 목소리": false = 낮은 편 (the table's male-speaker values), true = 높은 편
    std::map<juce::String, VoiceAdjust> voiceAdjust;
    VoiceAdjust voiceAdjustFor(const juce::String& id) const
    {
        const auto it = voiceAdjust.find(id);
        return it != voiceAdjust.end() ? it->second : VoiceAdjust {};
    }

    // 목소리 톤 (phase 5): one vocal EQ for the voice line in both modes. The defaults change nothing.
    // tone holds the bands' own settings (자세히 / 목소리 맞추기); toneTilt is the 중저음 <-> 하이 handle
    // (-10 ... +10), added on top when applied (ToneTilt.h effectiveTone).
    singdsp::ToneParams tone;
    float toneTilt = 0.0f;

    // other program's sound (process loop-back) -> send output only
    juce::String loopApp;        // executable name, e.g. "chrome.exe"; empty = off
    float loopVolume = 0.80f;
    bool loopInTalk = false;     // also send it in talk mode
    float loopOffsetMs = 0.0f;   // fine "beat alignment" on top of the automatic delay, -200 ... +200

    // song / monitor
    float mrVolume = 0.80f;
    bool monitorVoiceOn = true;
    float monitorVoiceVolume = 0.25f;  // about -12 dB: the monitor was never tested with real sound
    bool monitorMrOn = true;
    float monitorMrVolume = 0.25f;
    juce::String lastMrFile;     // a single file opened with "열기" (no song entry)
    juce::String currentSongId;  // song from the song list (songs.json); wins over lastMrFile
    float harmonyTrackVolume = 0.80f;  // the song's recorded harmony track

    // 소리 길 (A1 · A2 · B1 routing): the parts that have no old key (see Routing.h for what is stored where;
    // read and change it with the route:: functions)
    Routing routing;

    // screen: 심플 (false, the default) shows only the everyday controls in every window, 고급 (true) every
    // control and number. Only what is shown changes: nothing else in here depends on it.
    bool advancedView = false;

    // state
    bool firstRunDone = false;
    double measuredLoopMs = -1.0;  // last loop-back measurement (ms), -1 = never

    AppSettings();

    juce::var toVar() const;
    static AppSettings fromVar(const juce::var& v);

    bool saveTo(const juce::File& f) const;
    static AppSettings loadFrom(const juce::File& f, bool* ok = nullptr);

    static juce::File defaultFile();  // %APPDATA%\SingMode\settings.json
    // --data-dir <folder> (tests): settings.json and songs.json are read and written there instead
    static void setDataDirForTest(const juce::File& dir);

    bool operator==(const AppSettings& o) const;
    bool operator!=(const AppSettings& o) const { return !(*this == o); }
};

}  // namespace sm
