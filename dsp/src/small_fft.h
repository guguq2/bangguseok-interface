// small_fft.h - in-place iterative radix-2 complex FFT (internal). Tables are built once in
// init(); transform() does not allocate.
#pragma once

#include <cmath>
#include <complex>
#include <vector>

namespace singdsp {
namespace detail {

class SmallFft {
public:
    void init(int n) {
        size = n;
        tw.resize((size_t) n / 2);
        for (int i = 0; i < n / 2; ++i) tw[(size_t) i] = std::polar(1.0, -2.0 * 3.14159265358979323846 * i / n);
        rev.resize((size_t) n);
        int bits = 0;
        while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
            rev[(size_t) i] = r;
        }
    }
    int n() const { return size; }
    // forward transform (inverse = conjugate in, conjugate out, divide by n)
    void transform(std::complex<double>* x) const {
        for (int i = 0; i < size; ++i)
            if (rev[(size_t) i] > i) std::swap(x[i], x[rev[(size_t) i]]);
        for (int len = 2; len <= size; len <<= 1) {
            const int half = len / 2, step = size / len;
            for (int i = 0; i < size; i += len)
                for (int j = 0; j < half; ++j) {
                    const std::complex<double> t = x[i + j + half] * tw[(size_t) (j * step)];
                    x[i + j + half] = x[i + j] - t;
                    x[i + j] += t;
                }
        }
    }

private:
    int size = 0;
    std::vector<std::complex<double>> tw;
    std::vector<int> rev;
};

}  // namespace detail
}  // namespace singdsp
