#include "singdsp/singdsp.h"

namespace singdsp {

void applyScale(TuneParams& params) {
    static constexpr int kMajor[7] = {0, 2, 4, 5, 7, 9, 11};
    static constexpr int kMinor[7] = {0, 2, 3, 5, 7, 8, 10};
    int key = params.key % 12;
    if (key < 0) key += 12;
    if (params.scale == Scale::Chromatic) {
        params.noteEnabled.fill(true);
        return;
    }
    params.noteEnabled.fill(false);
    const int* steps = params.scale == Scale::Major ? kMajor : kMinor;
    for (int i = 0; i < 7; ++i) params.noteEnabled[static_cast<size_t>((key + steps[i]) % 12)] = true;
}

const char* version() { return "singdsp 0.4.1 (music key shift)"; }

}  // namespace singdsp
