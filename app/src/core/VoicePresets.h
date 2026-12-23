// VoicePresets.h - the voice changer's presets as the app shows them, and how a choice turns into
// DSP parameters. The values are NOT kept here: they come from the core's measured table
// dsp/tools/voice_presets.h (header-only, shared through the include path). This file only adds
// the order and grouping of the list, the "original voice" row and the user's adjustment.
#pragma once

#include "core/Settings.h"

#include <singdsp/singdsp.h>
#include <voice_presets.h>

#include <vector>

namespace sm {

struct VoicePreset {
    const char* id;                         // stored in settings.json (ASCII, never shown)
    int group;                              // 0 original, 1 people, 2 characters, 3 devices (a line between groups)
    const singdsp_presets::Preset* table;   // nullptr for "original"
    juce::String name() const;              // shown in the list
};

// row 0 is always "original" (no change at all); then people / characters / devices
const std::vector<VoicePreset>& voicePresets();
int voicePresetIndex(const juce::String& id);   // unknown / empty id -> 0 (original)

// what the engine applies for the current settings: the table's variant + the user's adjustment
struct VoiceChange {
    bool on = false;          // false = original voice (the talk path stays bit-exact)
    int preset = 0;           // row in voicePresets()
    bool snap = false;        // talk mode: true only for presets that hold one note (robot)
    int semitones = 0;        // variant + "높이", -12 ... +12
    bool formant = true;
    float throat = 1.0f;      // variant throat * "굵기" ratio, clipped to 0.5 ... 2.0
    int lockNote = -1;        // talk mode only
    singdsp::ColorParams color;
};

// low = the variant for a low (male) speaking voice, high = for a high (female) one
const singdsp_presets::Variant& voiceVariant(const VoicePreset& p, bool highVoice);
VoiceChange resolveVoiceChange(const AppSettings& s);
// talk mode: the table's variant as is (singdsp_presets::apply), with the user's 높이 / 굵기
singdsp::TuneParams talkTuneFor(const singdsp::TuneParams& base, const VoiceChange& vc);
// sing mode: auto-tune stays on with the song's notes; the move is added to the transpose (clipped
// to +-12), throat / formant from the variant; a locked note is never used (the melody stays)
singdsp::TuneParams singTuneFor(const singdsp::TuneParams& base, const VoiceChange& vc);

}  // namespace sm
