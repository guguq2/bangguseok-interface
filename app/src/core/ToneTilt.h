// ToneTilt.h - the 목소리 톤 basic handle "중저음 <-> 하이" (-10 ... +10) as band moves.
// Engineer's tilt: the side you turn toward comes up, the other side goes down a little, the
// 1.2 kHz band (the pivot) stays, and the level correction keeps the loudness. At the right end
// (하이, +10): 120 Hz shelf -1.5, 300 Hz -2, 4 kHz +4, 12 kHz shelf +4.5 dB. At the left end
// (중저음, -10): 120 Hz shelf +3.5, 300 Hz +4, 4 kHz -1.5, 12 kHz shelf -2 dB. Linear in between.
// The handle is applied on top of the band gains the user set in 자세히 (or 목소리 맞추기 set):
// applied gain = own gain + the handle's gain at its position, worked out afresh every time
// (never accumulated), so the handle at 0 adds exactly nothing.
#pragma once

#include <singdsp/singdsp.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace sm {

inline std::array<float, singdsp::ToneParams::kBands> toneTiltGains(float tilt)
{
    const float u = std::clamp(tilt, -10.0f, 10.0f) / 10.0f;
    if (u == 0.0f) return {};
    if (u > 0.0f) return { 0.0f, -1.5f * u, -2.0f * u, 0.0f, 4.0f * u, 4.5f * u };
    const float v = -u;
    return { 0.0f, 3.5f * v, 4.0f * v, 0.0f, -1.5f * v, -2.0f * v };
}

// what runs: the own settings plus the handle (each band within +-12 dB)
inline singdsp::ToneParams effectiveTone(const singdsp::ToneParams& own, float tilt)
{
    singdsp::ToneParams p = own;
    const auto t = toneTiltGains(tilt);
    for (size_t i = 1; i < p.bands.size(); ++i)
        if (t[i] != 0.0f) p.bands[i].gainDb = std::clamp(own.bands[i].gainDb + t[i], -12.0f, 12.0f);
    return p;
}

// the own gain that makes band `band` show `appliedDb` with the handle at `tilt` (자세히 edits)
inline float ownGainFor(float appliedDb, int band, float tilt)
{
    return std::clamp(appliedDb - toneTiltGains(tilt)[(size_t) band], -12.0f, 12.0f);
}

}  // namespace sm
