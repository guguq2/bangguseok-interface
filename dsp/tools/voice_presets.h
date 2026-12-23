// voice_presets.h - recommended voice-changer presets (data only), shared by singdsp_render and the
// tests. The app includes this same file (app/src/core/VoicePresets.cpp); this is the one table.
//
// Each preset has two variants: for a speaker with a low (male) voice and for one with a high
// (female) voice, because the same target needs a different shift from each starting point.
// VoiceColor matches the level of its tone group (cuts, drive, ring) to the voice entering it, so the
// level no longer depends on how loud the user speaks or on the shape of their voice spectrum;
// outGainDb is only a small trim for what follows the group (tremolo, echo) and for taste. Measured
// within +-2 dB of the dry voice for 3 vowel shapes x 110 / 134 / 230 Hz x input RMS -42 / -22 / -13
// dBFS, with the output peak <= 0.98 for an input peaking at 0.9 (testPresetLevels in
// tests/test_main.cpp).
// The presets describe voice types only (not any real person or product).
#pragma once

#include "singdsp/singdsp.h"

#include <cstring>

namespace singdsp_presets {

struct Variant {
    bool snap = false;
    int transpose = 0;
    bool formant = true;
    float throat = 1.0f;
    int lockNote = -1;          // >= 0: only this pitch class allowed (snap must be true), retune 0
    singdsp::ColorParams color;  // bypass is cleared when any colour value is set
};

struct Preset {
    const char* id;
    const char* nameKo;
    Variant male;    // speaker with a low voice
    Variant female;  // speaker with a high voice
};

inline singdsp::ColorParams col(float lowCut, float highCut, float drive, float ringHz, float ringMix, float tremHz,
                                float tremDepth, float echoMs, float echoFb, float echoMix, float gainDb) {
    singdsp::ColorParams c;
    c.bypass = false;
    c.lowCutHz = lowCut;
    c.highCutHz = highCut;
    c.drive = drive;
    c.ringHz = ringHz;
    c.ringMix = ringMix;
    c.tremoloHz = tremHz;
    c.tremoloDepth = tremDepth;
    c.echoMs = echoMs;
    c.echoFeedback = echoFb;
    c.echoMix = echoMix;
    c.outGainDb = gainDb;
    return c;
}

inline Variant v(bool snap, int tr, bool formant, float throat, int lock, const singdsp::ColorParams& c) {
    Variant x;
    x.snap = snap;
    x.transpose = tr;
    x.formant = formant;
    x.throat = throat;
    x.lockNote = lock;
    x.color = c;
    return x;
}

inline singdsp::ColorParams gainOnly(float db) { return col(0, 0, 0, 0, 1, 0, 0, 0, 0.3f, 0.3f, db); }

// clang-format off
inline const Preset kPresets[] = {
    // id          name           male speaker                                               female speaker
    {"female",    "여자 목소리",   v(false,  5, true,  0.80f, -1, gainOnly(-0.3f)),
                                  v(false,  2, true,  0.92f, -1, gainOnly(0.0f))},
    {"male",      "남자 목소리",   v(false, -3, true,  1.15f, -1, gainOnly(0.0f)),
                                  v(false, -6, true,  1.25f, -1, gainOnly(0.0f))},
    {"child",     "아이",          v(false,  9, true,  0.70f, -1, gainOnly(0.0f)),
                                  v(false,  5, true,  0.76f, -1, gainOnly(0.0f))},
    {"giant",     "거인",          v(false, -7, true,  1.45f, -1, col(0, 6000, 0, 0, 1, 0, 0, 90, 0.15f, 0.15f, 0.0f)),
                                  v(false, -12, true, 1.60f, -1, col(0, 6000, 0, 0, 1, 0, 0, 90, 0.15f, 0.15f, 0.0f))},
    {"helium",    "헬륨",          v(false,  8, false, 1.00f, -1, gainOnly(0.0f)),
                                  v(false,  6, false, 1.00f, -1, gainOnly(0.0f))},
    {"robot",     "로봇",          v(true,   0, true,  1.00f,  0, col(0, 0, 0.50f, 60, 0.6f, 0, 0, 0, 0.3f, 0.3f, 0.0f)),
                                  v(true,   0, true,  1.00f,  9, col(0, 0, 0.50f, 60, 0.6f, 0, 0, 0, 0.3f, 0.3f, 0.0f))},
    {"phone",     "전화",          v(false,  0, true,  1.00f, -1, col(300, 3400, 0.25f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f)),
                                  v(false,  0, true,  1.00f, -1, col(300, 3400, 0.25f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f))},
    {"radio",     "무전기",        v(false,  0, true,  1.00f, -1, col(500, 2600, 0.60f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f)),
                                  v(false,  0, true,  1.00f, -1, col(500, 2600, 0.60f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f))},
    {"cave",      "동굴",          v(false,  0, true,  1.00f, -1, col(0, 7000, 0, 0, 1, 0, 0, 220, 0.50f, 0.45f, -0.4f)),
                                  v(false,  0, true,  1.00f, -1, col(0, 7000, 0, 0, 1, 0, 0, 220, 0.50f, 0.45f, -0.4f))},
    {"megaphone", "확성기",        v(false,  0, true,  1.00f, -1, col(700, 4500, 0.60f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f)),
                                  v(false,  0, true,  1.00f, -1, col(700, 4500, 0.60f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f))},
    {"monster",   "괴물",          v(false, -8, true,  1.60f, -1, col(0, 0, 0.30f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f)),
                                  v(false, -12, true, 1.80f, -1, col(0, 0, 0.30f, 0, 1, 0, 0, 0, 0.3f, 0.3f, 0.0f))},
    {"alien",     "외계인",        v(false,  3, false, 1.00f, -1, col(0, 0, 0.30f, 300, 0.30f, 7, 0.25f, 0, 0.3f, 0.3f, 1.0f)),
                                  v(false,  3, false, 1.00f, -1, col(0, 0, 0.30f, 300, 0.30f, 7, 0.25f, 0, 0.3f, 0.3f, 1.0f))},
};
// clang-format on

inline const Preset* find(const char* id) {
    for (const Preset& p : kPresets)
        if (std::strcmp(p.id, id) == 0) return &p;
    return nullptr;
}

// Applies a variant on top of the user's tune settings (key/scale stay unless the preset locks a note).
inline void apply(const Variant& v, singdsp::TuneParams& tp, singdsp::ColorParams& cp) {
    tp.snap = v.snap;
    tp.transpose = v.transpose;
    tp.formant = v.formant;
    tp.throat = v.throat;
    if (v.lockNote >= 0) {
        tp.noteEnabled.fill(false);
        tp.noteEnabled[static_cast<size_t>(v.lockNote % 12)] = true;
        tp.retuneSpeed = 0.0f;
        tp.humanize = 0.0f;
        tp.flexTune = 0.0f;
        tp.naturalVibrato = 0.0f;
    }
    cp = v.color;
}

}  // namespace singdsp_presets
