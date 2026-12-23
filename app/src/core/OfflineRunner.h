// OfflineRunner.h - command-line test modes (no window, no sound from real devices).
#pragma once

#include <juce_core/juce_core.h>

namespace sm {

// --list-devices : input and output device names (UTF-8 text)
juce::String listDevicesText();

// --selftest <in.wav> <out.wav> [--mode sing|talk] [--mr <mr.wav>] [--reverb 0..100] [--retune ms] [--transpose n]
// Runs the engine offline and writes the send output. Returns the process exit code.
int runSelftest(const juce::StringArray& args, juce::String& report);

}  // namespace sm
