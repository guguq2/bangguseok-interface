// music_tuning.h - development knobs of the MusicShifter (not part of the public API).
//
// The defaults are the shipped behaviour. singdsp_render reads SINGDSP_MUSIC_TUNE (or
// --music-tune) so that settings can be compared on real material without a rebuild.
// The values are read in MusicShifter::prepare().
#pragma once

namespace singdsp {
namespace detail {

struct MusicTuning {
    int frame = 0;          // FFT size; 0 = about 170 ms (8192 at 44.1 / 48 kHz)
    int hopDivUp = 4;       // synthesis hop = frame / hopDivUp for up shifts
    int hopDivDown = 8;     // ... and frame / hopDivDown for down shifts
    double tolDb = 60.0;    // bins this far under the frame maximum get plain time integration
    int heap = 1;           // 1: phase-gradient heap integration, 0: plain per-bin time integration
    double gd = 1.0;        // group-delay scaling: content at local time tau is placed at (1 + gd (r - 1)) tau
    int ampMode = 2;        // window correction of moved content: 0 off, 1 every bin, 2 bins set along frequency
    double gamma = 1.0;     // strength of that correction (exponent)
    int gdMode = 1;         // local time from 1: reassignment (time-weighted window), 0: phase step between bins
    double riseDb = 0.0;    // a bin this much louder than in the previous frame starts as a pure time shift (0 = off)
};

// Process-wide settings used by the next prepare().
MusicTuning& musicTuning();

// Parses "frame=8192,up=4,down=8,tol=60,heap=1,gd=1,amp=2,gamma=1,gdmode=1,rise=0"
// (unknown keys are ignored).
void setMusicTuning(const char* spec);

}  // namespace detail
}  // namespace singdsp
