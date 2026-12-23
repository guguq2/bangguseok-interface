// DeviceTest.h - "--devicetest" command-line checks on the real Windows audio devices.
// Nothing is written to disk except the report; microphone audio is never stored.
// Test tones are only ever sent to virtual devices (VB-Cable "CABLE Input" or "Steam Streaming ..."),
// never to speakers or headphones, and only after checking that no other program is listening to them.
// Without --out / --in / --mic the devices are picked the same way on any PC: a virtual output
// (AudioIO::chooseTestOutput), the capture that hears it, and the Windows default microphone.
//
//   --devicetest list
//   --devicetest loop    [--out <part of name>] [--in <part of name>] [--seconds 30] [--buffer n] [--type <wasapi type>]
//   --devicetest engine  [--mic <part of name>] [--out <part of name>] [--seconds 30] [--buffer n] [--type <wasapi type>]
//   --devicetest missing           saved devices that do not exist -> no crash, setup needed
//   --devicetest settings          %APPDATA%\SingMode\settings.json save -> reload (original restored)
// (--devicetest latency / shell run inside the app object, see Main.cpp)
#pragma once

#include <juce_core/juce_core.h>

namespace sm {

int runDeviceTest(const juce::StringArray& args, juce::String& report);

// shared helpers
juce::String argValue(const juce::StringArray& a, const juce::String& key, const juce::String& def = {});
juce::String findDeviceName(const juce::StringArray& names, const juce::String& part);
bool isSafeTestOutput(const juce::String& outputName);  // virtual devices only (Steam, CABLE Input)

}  // namespace sm
