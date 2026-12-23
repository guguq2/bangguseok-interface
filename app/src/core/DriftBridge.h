// DriftBridge.h - lock-free single-producer / single-consumer stereo bridge between two audio devices
// running on different clocks (the engine -> an A bus output). Adaptive resampling after F. Adriaensen,
// "Controlling adaptive resampling" (LAC 2012, the zita-ajbridge method):
//   - the fill level the controller sees is corrected with the time since the producer's last write
//     (both sides pass their callback time), so the block sawtooth (+-half a producer block) is not
//     part of the error the loop reacts to;
//   - a PI loop (natural frequency ~0.05 Hz, damping ~0.8) on that filtered error sets the resampling
//     ratio, limited to +-2000 ppm (real device clocks differ by tens to a few hundred ppm);
//   - a 16-tap Kaiser windowed-sinc interpolator, 256 phases with linear interpolation between them.
//     At an exact phase 0 it passes the input through unchanged.
// Without time stamps (time < 0) it works on the raw fill level like the old DriftFifo.
// push() and pull() never allocate or lock. configure() is not real-time (call before a device starts).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sm {

class DriftBridge {
public:
    static constexpr int kTaps = 16, kHalf = 8, kPhases = 256;

    explicit DriftBridge(int capacityPow2 = 1 << 15)
        : cap((uint64_t) capacityPow2), mask((uint64_t) capacityPow2 - 1),
          bufL((size_t) capacityPow2, 0.0f), bufR((size_t) capacityPow2, 0.0f)
    {
        for (auto& t : coef) t.assign((size_t) (kPhases + 1) * kTaps, 0.0f);
        buildTable(0, 1.0);
        buildTable(1, 1.0);
    }

    // producerRate / consumerRate: nominal device rates. targetFrames: the fill wanted right after a pull
    // (on average, as with DriftFifo: the delay through the bridge is about target + one pull)
    void configure(double producerRate, double consumerRate, int targetFrames)
    {
        const double nom = producerRate / std::max(1.0, consumerRate);
        nominal.store(nom);
        prodRate.store(std::max(1.0, producerRate));
        consRate.store(std::max(1.0, consumerRate));
        target.store(std::clamp(targetFrames, 32, (int) cap / 2));
        // the same nominal rate: full band (and an exact pass-through at phase 0); downsampling: cut below
        // the new Nyquist
        const double fc = std::abs(nom - 1.0) < 0.01 ? 1.0 : 0.95 * std::min(1.0, 1.0 / nom);
        const int act = active.load();
        if (fc == tableFc[(size_t) act]) {
            pendingTable.store(act);
        } else {
            const int spare = 1 - act;
            if (fc != tableFc[(size_t) spare]) buildTable(spare, fc);
            pendingTable.store(spare);
        }
        requestReset();
    }

    void requestReset() { resetFlag.store(true); }

    // ---- producer side (one thread). timeSec: the callback time (same clock as the consumer's), or < 0
    int push(const float* l, const float* r, int n, double timeSec = -1.0)
    {
        const uint64_t w = writePos.load(std::memory_order_relaxed);
        const uint64_t rd = readPos.load(std::memory_order_acquire);
        const uint64_t used = w - std::min(w, rd);
        const int freeFrames = (int) (cap - std::min(cap, used));
        int todo = n;
        if (todo > freeFrames) {
            // a stalled consumer fills the ring: one event for the whole stall, not one per block
            if (!overflowing.exchange(true, std::memory_order_relaxed)) {
                overflows.fetch_add(1, std::memory_order_relaxed);
                events.fetch_add(1, std::memory_order_relaxed);
            }
            todo = freeFrames;
        } else {
            overflowing.store(false, std::memory_order_relaxed);
        }
        for (int i = 0; i < todo; ++i) {
            const size_t k = (size_t) ((w + (uint64_t) i) & mask);
            bufL[k] = l[i];
            bufR[k] = r != nullptr ? r[i] : l[i];
        }
        pushTime.store(timeSec, std::memory_order_relaxed);
        pushFrames.store(n, std::memory_order_relaxed);
        writePos.store(w + (uint64_t) todo, std::memory_order_release);
        return todo;
    }

    // ---- consumer side (one thread). Always fills n frames (silence while priming).
    void pull(float* outL, float* outR, int n, double timeSec = -1.0)
    {
        if (resetFlag.exchange(false)) {
            active.store(pendingTable.load());
            idx = writePos.load(std::memory_order_acquire);
            readPos.store(idx > (uint64_t) kHalf ? idx - (uint64_t) kHalf : 0, std::memory_order_release);
            frac = 0.0;
            primed = false;
            integ = 0.0;
            adj = 0.0;
            errF = 0.0;
            lastT = -1.0;
        }
        const float* table = coef[(size_t) active.load(std::memory_order_relaxed)].data();
        const int tgt = target.load(std::memory_order_relaxed);
        const uint64_t w = writePos.load(std::memory_order_acquire);

        // far too much in hand (the consumer stalled, or the producer burst): drop the surplus at once
        // (counted) instead of draining it for minutes at the +-2000 ppm limit
        if (primed && w > idx && (double) (w - idx) > 2.0 * (tgt + n) + 4096.0) {
            idx = w - (uint64_t) (tgt + n);
            frac = 0.0;
            integ = 0.0;
            errF = 0.0;
            adj = 0.0;
            resyncs.fetch_add(1, std::memory_order_relaxed);
            if (!overflowing.load(std::memory_order_relaxed)) events.fetch_add(1, std::memory_order_relaxed);   // else counted
        }

        if (!primed) {
            // start with target + n in hand: the fill after this pull is the target
            if (w >= idx + (uint64_t) (tgt + n + kHalf) + 1 && w > (uint64_t) (tgt + n + kHalf)) {
                idx = w - (uint64_t) (tgt + n);
                frac = 0.0;
                primed = true;
                integ = 0.0;
                adj = 0.0;
                errF = 0.0;
            } else {
                std::fill(outL, outL + n, 0.0f);
                if (outR) std::fill(outR, outR + n, 0.0f);
                ++pulls;
                return;
            }
        }

        const double step = nominal.load(std::memory_order_relaxed) * (1.0 + adj);
        int i = 0;
        float taps[kTaps];
        for (; i < n; ++i) {
            if (idx + (uint64_t) kHalf >= w) {   // need x[idx-7 .. idx+8]
                underflows.fetch_add(1, std::memory_order_relaxed);
                events.fetch_add(1, std::memory_order_relaxed);
                primed = false;
                break;
            }
            const double pos = frac * kPhases;
            int p = (int) pos;
            if (p >= kPhases) p = kPhases - 1;
            const float t = (float) (pos - p);
            const float* a = table + (size_t) p * kTaps;
            const float* b = a + kTaps;
            float yl = 0.0f, yr = 0.0f;
            const uint64_t base = idx - (uint64_t) (kHalf - 1);
            if (t == 0.0f) {
                for (int k = 0; k < kTaps; ++k) taps[k] = a[k];
            } else {
                for (int k = 0; k < kTaps; ++k) taps[k] = a[k] + t * (b[k] - a[k]);
            }
            for (int k = 0; k < kTaps; ++k) {
                const size_t q = (size_t) ((base + (uint64_t) k) & mask);
                yl += taps[k] * bufL[q];
                yr += taps[k] * bufR[q];
            }
            outL[i] = yl;
            if (outR) outR[i] = yr;
            frac += step;
            const double whole = std::floor(frac);
            idx += (uint64_t) whole;
            frac -= whole;
        }
        for (int j = i; j < n; ++j) {
            outL[j] = 0.0f;
            if (outR) outR[j] = 0.0f;
        }
        readPos.store(idx > (uint64_t) kHalf ? idx - (uint64_t) kHalf : 0, std::memory_order_release);
        ++pulls;
        if (!primed) return;

        // ---- ratio control
        const uint64_t w2 = writePos.load(std::memory_order_acquire);
        const double fill = (double) (w2 - idx) - frac;
        const double pr = prodRate.load(std::memory_order_relaxed);
        const double cr = consRate.load(std::memory_order_relaxed);
        double virt = fill, setpoint = (double) tgt;
        const double tp = pushTime.load(std::memory_order_relaxed);
        if (timeSec >= 0.0 && tp >= 0.0) {
            // the producer's audio runs on between its writes: count what it "has made" since the last one
            const int np = std::max(1, pushFrames.load(std::memory_order_relaxed));
            const double since = std::clamp(timeSec - tp, 0.0, (double) np / pr);
            virt = fill + since * pr;
            setpoint = (double) tgt + 0.5 * np;   // the raw fill after a pull then averages the target
        }
        double dt = (double) n / cr;
        if (timeSec >= 0.0 && lastT >= 0.0) dt = std::clamp(timeSec - lastT, 0.25 * dt, 4.0 * dt);
        lastT = timeSec;
        const double err = virt - setpoint;
        const double a = 1.0 - std::exp(-dt / kFilterSec);
        errF += a * (err - errF);
        const double kp = kKp / pr, ki = kKi / pr;
        integ = std::clamp(integ + errF * dt, -kMaxAdj / ki, kMaxAdj / ki);
        adj = std::clamp(kp * errF + ki * integ, -kMaxAdj, kMaxAdj);

        lastFill.store((float) fill, std::memory_order_relaxed);
        lastErr.store((float) errF, std::memory_order_relaxed);
        lastAdj.store((float) adj, std::memory_order_relaxed);
    }

    // ---- stats (any thread)
    int underflowCount() const { return underflows.load(); }
    int overflowCount() const { return overflows.load(); }
    int resyncCount() const { return resyncs.load(); }
    // audible breaks: each underflow, each stall (a full ring and the resync after it count once)
    int dropoutCount() const { return events.load(); }
    bool isPrimedForTest() const { return primed; }
    float fillFrames() const { return lastFill.load(); }        // raw fill after the last pull
    float errorFrames() const { return lastErr.load(); }        // filtered, time-corrected distance from the set point
    float ratioAdjust() const { return lastAdj.load(); }        // e.g. 0.0002 = +200 ppm
    int targetFrames() const { return target.load(); }
    void clearStats() { underflows.store(0); overflows.store(0); resyncs.store(0); events.store(0); }

    // the interpolation kernel for a fractional position (tests)
    float tapForTest(double fracPos, int k) const
    {
        const float* table = coef[(size_t) active.load()].data();
        const double pos = fracPos * kPhases;
        int p = std::min(kPhases - 1, (int) pos);
        const float t = (float) (pos - p);
        return table[(size_t) p * kTaps + (size_t) k] + t * (table[(size_t) (p + 1) * kTaps + (size_t) k] - table[(size_t) p * kTaps + (size_t) k]);
    }

    static constexpr double kKp = 0.48, kKi = 0.096;   // per frame, scaled by 1/producer rate: wn 0.31 rad/s, zeta ~0.8 at any rate
    static constexpr double kFilterSec = 0.25, kMaxAdj = 0.002;

private:
    static double besselI0(double x)
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
            if (term < 1.0e-12 * sum) break;
        }
        return sum;
    }

    // tap k of phase p reads x[idx - 7 + k]; its kernel position is (k - 7) - p / kPhases
    void buildTable(int which, double fc)
    {
        constexpr double beta = 8.0, pi = 3.14159265358979323846;
        auto& t = coef[(size_t) which];
        const double i0b = besselI0(beta);
        for (int p = 0; p <= kPhases; ++p) {
            const double fr = (double) p / kPhases;
            double sum = 0.0;
            double h[kTaps];
            for (int k = 0; k < kTaps; ++k) {
                const double x = (double) (k - (kHalf - 1)) - fr;
                const double sx = fc * x;
                const double sinc = std::abs(sx) < 1.0e-12 ? 1.0 : std::sin(pi * sx) / (pi * sx);
                const double r = x / (double) kHalf;
                const double win = std::abs(r) >= 1.0 ? 0.0 : besselI0(beta * std::sqrt(1.0 - r * r)) / i0b;
                h[k] = fc * sinc * win;
                sum += h[k];
            }
            for (int k = 0; k < kTaps; ++k) t[(size_t) p * kTaps + (size_t) k] = (float) (h[k] / sum);   // unity at DC
            if (fc == 1.0 && (p == 0 || p == kPhases)) {   // exact pass-through at the sample points
                for (int k = 0; k < kTaps; ++k) t[(size_t) p * kTaps + (size_t) k] = 0.0f;
                t[(size_t) p * kTaps + (size_t) (p == 0 ? kHalf - 1 : kHalf)] = 1.0f;
            }
        }
        tableFc[(size_t) which] = fc;
    }

    const uint64_t cap, mask;
    std::vector<float> bufL, bufR;
    std::array<std::vector<float>, 2> coef;   // [phase][tap], heap (the engine may live on a stack in tests)
    std::array<double, 2> tableFc { 0.0, 0.0 };
    std::atomic<int> active { 0 }, pendingTable { 0 };
    std::atomic<uint64_t> writePos { 0 }, readPos { 0 };
    std::atomic<bool> resetFlag { true };
    std::atomic<double> nominal { 1.0 }, prodRate { 48000.0 }, consRate { 48000.0 }, pushTime { -1.0 };
    std::atomic<int> pushFrames { 0 };
    std::atomic<int> target { 1024 };
    std::atomic<int> underflows { 0 }, overflows { 0 }, resyncs { 0 }, events { 0 };
    std::atomic<bool> overflowing { false };
    std::atomic<float> lastFill { 0.0f }, lastAdj { 0.0f }, lastErr { 0.0f };

    // consumer-only state
    uint64_t idx = 0;
    double frac = 0.0, adj = 0.0, integ = 0.0, errF = 0.0, lastT = -1.0;
    bool primed = false;
    long long pulls = 0;
};

}  // namespace sm
