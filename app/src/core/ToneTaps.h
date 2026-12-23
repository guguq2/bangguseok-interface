// ToneTaps.h - lock-free hand-over of audio from the audio thread to the message thread for the
// 목소리 톤 features: the spectrum display (voice before / after the EQ) and the 목소리 맞추기
// listener (microphone). Single producer (audio thread), single consumer (message thread). The
// audio thread never waits: when the reader falls behind, new samples are dropped and counted.
// Nothing is written anywhere else; the samples only pass through memory.
#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <vector>

namespace sm {

class FloatTap {
public:
    explicit FloatTap(int capacity, int channels = 1) : fifo(capacity), chans(channels)
    {
        for (int c = 0; c < channels; ++c) data[c].assign((size_t) capacity, 0.0f);
    }
    // audio thread; only while wanted
    void push(const float* const* src, int n)
    {
        int s1, n1, s2, n2;
        fifo.prepareToWrite(n, s1, n1, s2, n2);
        for (int c = 0; c < chans; ++c) {
            if (n1 > 0) std::copy(src[c], src[c] + n1, data[c].begin() + s1);
            if (n2 > 0) std::copy(src[c] + n1, src[c] + n1 + n2, data[c].begin() + s2);
        }
        fifo.finishedWrite(n1 + n2);
        if (n1 + n2 < n) dropped.fetch_add(n - n1 - n2, std::memory_order_relaxed);
    }
    // message thread: up to maxN samples per channel into dst[c]; returns the count
    int pull(float* const* dst, int maxN)
    {
        int s1, n1, s2, n2;
        fifo.prepareToRead(maxN, s1, n1, s2, n2);
        for (int c = 0; c < chans; ++c) {
            if (n1 > 0) std::copy(data[c].begin() + s1, data[c].begin() + s1 + n1, dst[c]);
            if (n2 > 0) std::copy(data[c].begin() + s2, data[c].begin() + s2 + n2, dst[c] + n1);
        }
        fifo.finishedRead(n1 + n2);
        return n1 + n2;
    }
    // message thread: throw away what is waiting (safe while the producer pushes)
    void drain()
    {
        float a[512], b[512];
        float* d[2] = { a, b };
        while (pull(d, 512) > 0) {}
    }
    std::atomic<bool> wanted { false };
    std::atomic<int> dropped { 0 };

private:
    juce::AbstractFifo fifo;
    int chans;
    std::vector<float> data[2];
};

}  // namespace sm
