// LatencyProbe.h - loop-back latency measurement. The send output gets a short click; a
// capture device (usually "CABLE Output") listens for it. Both sides stamp the click with
// the callback start time + sample offset on one shared clock, so the difference is the
// path "app output -> virtual cable -> what Discord/OBS would capture".
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

namespace sm {

class LatencyProbe {
public:
    static constexpr int maxClicks = 8;

    // ---- control (message thread)
    void start(int clicks = 5, double intervalSec = 0.35)
    {
        clicks = std::clamp(clicks, 1, maxClicks);
        results.store(0);
        misses.store(0);
        interval.store(intervalSec);
        waiting.store(false);
        remaining.store(clicks);
        startFlag.store(true);
    }
    void cancel() { remaining.store(0); waiting.store(false); }
    bool isRunning() const { return remaining.load() > 0 || waiting.load(); }
    int resultCount() const { return results.load(); }
    int missCount() const { return misses.load(); }
    float result(int i) const { return values[(size_t) std::clamp(i, 0, maxClicks - 1)].load(); }

    // median of the collected values in ms, or -1
    double medianMs() const
    {
        const int n = results.load();
        if (n <= 0) return -1.0;
        std::vector<float> v;
        for (int i = 0; i < n; ++i) v.push_back(values[(size_t) i].load());
        std::sort(v.begin(), v.end());
        return n % 2 ? v[(size_t) n / 2] : 0.5 * (v[(size_t) n / 2 - 1] + v[(size_t) n / 2]);
    }

    // ---- emit side (send-output audio thread). Adds the click into the output.
    void emit(float* l, float* r, int n, double sampleRate, double callbackTimeSec)
    {
        if (startFlag.exchange(false)) { countdown = (int) (0.15 * sampleRate); burstPos = -1; }
        if (pendingInterval.exchange(false)) countdown = (int) (interval.load() * sampleRate);

        int i = 0;  // finish a click that started in the previous block
        if (burstPos >= 0) {
            for (; i < n && burstPos < burstLen; ++i) addSample(l, r, i, burstSample(burstPos++));
            if (burstPos >= burstLen) burstPos = -1;
        }

        if (waiting.load()) {
            if (callbackTimeSec - emitTime.load() > 1.0) {  // never came back
                misses.fetch_add(1);
                waiting.store(false);
                countdown = (int) (interval.load() * sampleRate);
            }
            return;
        }
        if (remaining.load() <= 0) return;
        if (countdown >= n) { countdown -= n; return; }

        const int k = std::max(countdown, i);
        countdown = 0;
        // stamp the moment the click crosses the detection threshold (same point the capture side finds)
        emitTime.store(callbackTimeSec + (double) (k + crossIndex()) / sampleRate);
        remaining.fetch_sub(1);
        waiting.store(true);
        burstPos = 0;
        for (int j = k; j < n && burstPos < burstLen; ++j) addSample(l, r, j, burstSample(burstPos++));
        if (burstPos >= burstLen) burstPos = -1;
    }

    // ---- capture side (capture-device audio thread)
    void capture(const float* in, int n, double sampleRate, double callbackTimeSec)
    {
        if (!waiting.load() || in == nullptr) return;
        for (int i = 0; i < n; ++i) {
            if (std::fabs(in[i]) > threshold) {
                // the last sample of the block arrived at about callbackTimeSec
                const double t = callbackTimeSec - (double) (n - 1 - i) / sampleRate;
                const double ms = (t - emitTime.load()) * 1000.0;
                if (ms > -5.0 && ms < 1000.0) {
                    const int idx = results.load();
                    if (idx < maxClicks) {
                        values[(size_t) idx].store((float) std::max(0.0, ms));
                        results.store(idx + 1);
                    }
                } else {
                    misses.fetch_add(1);
                }
                waiting.store(false);
                pendingInterval.store(true);
                return;
            }
        }
    }

private:
    static constexpr int burstLen = 48;
    static constexpr float threshold = 0.2f;
    static void addSample(float* l, float* r, int i, float v) { l[i] += v; if (r) r[i] += v; }
    static int crossIndex()
    {
        for (int i = 0; i < burstLen; ++i) if (burstSample(i) > threshold) return i;
        return 0;
    }
    static float burstSample(int i)
    {
        // single-signed raised-cosine pulse, peak 0.6
        const float x = (float) i / (float) (burstLen - 1);
        return 0.6f * 0.5f * (1.0f - std::cos(2.0f * 3.14159265f * x));
    }

    std::atomic<int> remaining { 0 }, results { 0 }, misses { 0 };
    std::atomic<bool> waiting { false }, startFlag { false }, pendingInterval { false };
    std::atomic<double> emitTime { 0.0 }, interval { 0.35 };
    std::array<std::atomic<float>, maxClicks> values {};

    // emit-thread state
    int countdown = 0, burstPos = -1;
};

}  // namespace sm
