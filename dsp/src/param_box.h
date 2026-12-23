// Lock-free hand-over of a parameter struct from any non-audio thread to the audio thread.
// Triple buffer: the audio thread never waits. Writers serialise among themselves with a
// tiny spin flag (writers are UI/control threads, never the audio thread).
#pragma once

#include <atomic>

namespace singdsp {
namespace detail {

template <class T>
class ParamBox {
public:
    // Any non-audio thread.
    void write(const T& v) {
        while (writerBusy_.test_and_set(std::memory_order_acquire)) {
        }
        slots_[writeIdx_] = v;
        writeIdx_ = middle_.exchange(writeIdx_ | kFresh, std::memory_order_acq_rel) & kIndexMask;
        writerBusy_.clear(std::memory_order_release);
    }

    // Audio thread only. Returns true and copies the newest value if one arrived since the last read.
    bool read(T& out) {
        if ((middle_.load(std::memory_order_acquire) & kFresh) == 0) return false;
        readIdx_ = middle_.exchange(readIdx_, std::memory_order_acq_rel) & kIndexMask;
        out = slots_[readIdx_];
        return true;
    }

private:
    static constexpr int kFresh = 4;
    static constexpr int kIndexMask = 3;
    T slots_[3]{};
    int writeIdx_ = 0;  // owned by writers
    int readIdx_ = 1;   // owned by the audio thread
    std::atomic<int> middle_{2};
    std::atomic_flag writerBusy_ = ATOMIC_FLAG_INIT;
};

}  // namespace detail
}  // namespace singdsp
