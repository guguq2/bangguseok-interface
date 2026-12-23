#pragma once

#include <juce_core/juce_core.h>

namespace sm::win {

// Writes UTF-8 text to the parent console / redirected stdout (the app is a GUI program).
void writeStdout(const juce::String& text);

// this process's memory (tests / measurements): committed private bytes and working set, now and peak
struct ProcessMemory { double privateMB = 0, peakPrivateMB = 0, workingSetMB = 0, peakWorkingSetMB = 0; };
ProcessMemory processMemory();
// Dark title bar for a top-level window (Windows 11).
void useDarkTitleBar(void* nativeHandle);

// Other processes that currently have an ACTIVE audio session on the endpoint whose friendly
// name equals `deviceName` ("pid name" each). Used by --devicetest to make sure nobody (Discord,
// OBS, a game) is listening to a virtual device before test tones are sent into it.
juce::StringArray activeSessionsOnEndpoint(const juce::String& deviceName, bool captureEndpoint);
// what kind of output a playback device says it is (PKEY_AudioEndpoint_FormFactor): 1 speakers,
// 3 headphones, 5 headset, ... 10 unknown; -1 when it cannot be read. Read only.
int endpointFormFactor(const juce::String& renderDeviceName);

// Windows "communications activity" ducking (Sound > Communications), read only:
// 0 mute others, 1 reduce 80 % (also when the value is missing: the Windows default), 2 reduce 50 %,
// 3 do nothing.
int userDuckingPreference();

// Opt this process's audio sessions on the given playback devices out of that ducking
// (IAudioSessionControl2::SetDuckingPreference(TRUE)). Returns how many sessions accepted it;
// `log` gets one line per device. Never touches another process's session.
int excludeOwnSessionsFromDucking(const juce::StringArray& renderDeviceNames, juce::String& log);

// Read only: active sessions ("pid name") on the default communications playback and recording
// devices - the streams that make Windows duck the others.
juce::StringArray communicationSessions();

// Delivers WM_HOTKEY(id) to `hwnd` synchronously (tests: no key is pressed, nothing global).
void sendHotkeyMessage(void* hwnd, int id);

// true when the tray icon of `hwnd` (JUCE uses uID = hwnd) is registered with the shell.
bool trayIconRegistered(void* hwnd);

}  // namespace sm::win
