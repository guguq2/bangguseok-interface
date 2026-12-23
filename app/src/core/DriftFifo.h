// DriftFifo.h - lock-free single-producer / single-consumer stereo FIFO that bridges two
// audio devices running on different clocks. The consumer resamples with a slowly
// adjusted ratio so the fill level stays near a target: no overflow, no underrun and no
// creeping delay, even when the two devices drift apart.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sm {

class DriftFifo {
public:
    explicit DriftFifo(int capacityPow2 = 1 << 15)
        : cap((uint64_t) capacityPow2), mask((uint64_t) capacityPow2 - 1),
          bufL((size_t) capacityPow2, 0.0f), bufR((size_t) capacityPow2, 0.0f) {}

    // ---- configuration (call while neither side is running, or follow with requestReset())
    // producerRate/consumerRate: nominal device rates. targetFrames: wanted fill level.
    void configure(double producerRate, double consumerRate, int targetFrames)
    {
        nominal.store(producerRate / std::max(1.0, consumerRate));
        consRate.store(std::max(1.0, consumerRate));
        target.store(std::clamp(targetFrames, 16, (int) cap / 2));
        requestReset();
    }

    void requestReset() { resetFlag.store(true); }

    // ---- producer side (one thread)
    int push(const float* l, const float* r, int n)
    {
        const uint64_t w = writePos.load(std::memory_order_relaxed);
        const uint64_t rd = readPos.load(std::memory_order_acquire);
        const uint64_t used = w - rd;
        const int freeFrames = (int) (cap - std::min(cap, used));
        int todo = n;
        if (todo > freeFrames) {
            overflows.fetch_add(1, std::memory_order_relaxed);
            todo = freeFrames;
        }
        for (int i = 0; i < todo; ++i) {
            const size_t k = (size_t) ((w + (uint64_t) i) & mask);
            bufL[k] = l[i];
            bufR[k] = r != nullptr ? r[i] : l[i];
        }
        writePos.store(w + (uint64_t) todo, std::memory_order_release);
        return todo;
    }

    // ---- consumer side (one thread). Always fills n frames (silence while priming).
    void pull(float* outL, float* outR, int n)
    {
        if (resetFlag.exchange(false)) {
            idx = writePos.load(std::memory_order_acquire);
            readPos.store(idx > 0 ? idx - 1 : 0, std::memory_order_release);
            frac = 0.0;
            primed = false;
            integ = 0.0;
            fillAvg = -1.0;
        }

        const int tgt = target.load(std::memory_order_relaxed);
        const uint64_t w = writePos.load(std::memory_order_acquire);

        if (!primed) {
            // start with target + n in hand so the fill after this pull is already the target:
            // the delay through the FIFO (target + one pull) holds from the first block on
            if (w >= idx + (uint64_t) (tgt + n) + 3) {
                idx = w - (uint64_t) (tgt + n);
                frac = 0.0;
                primed = true;
                fillAvg = (double) tgt;
            } else {
                std::fill(outL, outL + n, 0.0f);
                if (outR) std::fill(outR, outR + n, 0.0f);
                return;
            }
        }

        const double step = nominal.load(std::memory_order_relaxed) * (1.0 + adj);
        int i = 0;
        for (; i < n; ++i) {
            if (idx + 2 >= w) {  // need x[idx-1 .. idx+2]
                underflows.fetch_add(1, std::memory_order_relaxed);
                primed = false;
                break;
            }
            const size_t km1 = (size_t) ((idx - 1) & mask), k0 = (size_t) (idx & mask),
                         k1 = (size_t) ((idx + 1) & mask), k2 = (size_t) ((idx + 2) & mask);
            const float f = (float) frac;
            outL[i] = hermite(bufL[km1], bufL[k0], bufL[k1], bufL[k2], f);
            if (outR) outR[i] = hermite(bufR[km1], bufR[k0], bufR[k1], bufR[k2], f);
            frac += step;
            const double whole = std::floor(frac);
            idx += (uint64_t) whole;
            frac -= whole;
        }
        for (int j = i; j < n; ++j) {
            outL[j] = 0.0f;
            if (outR) outR[j] = 0.0f;
        }
        readPos.store(idx > 0 ? idx - 1 : 0, std::memory_order_release);

        // ---- ratio control (PI on the smoothed fill level)
        const double fill = (double) (writePos.load(std::memory_order_acquire) - idx) - frac;
        const double sr = consRate.load(std::memory_order_relaxed);
        const double dt = (double) n / sr;
        const double a = 1.0 - std::exp(-dt / 0.5);  // 0.5 s smoothing
        fillAvg = fillAvg < 0.0 ? fill : fillAvg + a * (fill - fillAvg);
        const double err = (fillAvg - (double) tgt) / (double) tgt;
        integ = std::clamp(integ + err * dt, -5.0, 5.0);
        adj = std::clamp(kP * err + kI * integ, -maxAdj, maxAdj);

        lastFill.store((float) fill, std::memory_order_relaxed);
        lastAdj.store((float) adj, std::memory_order_relaxed);
    }

    // ---- stats (any thread)
    int underflowCount() const { return underflows.load(); }
    int overflowCount() const { return overflows.load(); }
    float fillFrames() const { return lastFill.load(); }
    float ratioAdjust() const { return lastAdj.load(); }
    int targetFrames() const { return target.load(); }
    void clearStats() { underflows.store(0); overflows.store(0); }

private:
    static float hermite(float xm1, float x0, float x1, float x2, float t)
    {
        const float c1 = 0.5f * (x1 - xm1);
        const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    }

    const uint64_t cap, mask;
    std::vector<float> bufL, bufR;
    std::atomic<uint64_t> writePos { 0 }, readPos { 0 };
    std::atomic<bool> resetFlag { true };
    std::atomic<double> nominal { 1.0 }, consRate { 48000.0 };
    std::atomic<int> target { 1024 };
    std::atomic<int> underflows { 0 }, overflows { 0 };
    std::atomic<float> lastFill { 0.0f }, lastAdj { 0.0f };

    // consumer-only state
    uint64_t idx = 1;
    double frac = 0.0, adj = 0.0, integ = 0.0, fillAvg = -1.0;
    bool primed = false;

    static constexpr double kP = 0.01, kI = 0.0005, maxAdj = 0.01;
};

}  // namespace sm
