// Prints the regression hashes (and optionally dumps raw float outputs) for the current build.
// usage: singdsp_regress_print [dumpDir]
#include "regress_cases.h"

#include <cstdio>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    for (int i = 0; i < regress::kCases; ++i) {
        auto y = regress::render(i);
        std::printf("case %d 0x%016llxull  // %s\n", i, static_cast<unsigned long long>(regress::fnv(y)), regress::caseAt(i).name);
        if (argc > 1) {
            std::ofstream f(std::string(argv[1]) + "/case" + std::to_string(i) + ".f32", std::ios::binary);
            f.write(reinterpret_cast<const char*>(y.data()), static_cast<std::streamsize>(y.size() * sizeof(float)));
        }
    }
    return 0;
}
