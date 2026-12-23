#include "core/MrPlayer.h"

#include <singdsp/singdsp.h>

#include <cmath>
#include <cstring>

namespace sm {

class MrPlayer::Worker : public juce::Thread {
public:
    explicit Worker(MrPlayer& p) : juce::Thread("SingMode MR reader"), owner(p) {}
    void run() override
    {
        while (!threadShouldExit()) {
            owner.service();
            wait(5);
        }
    }

private:
    MrPlayer& owner;
};

// renders key-shifted copies; one job at a time, a newer request makes the running one stop
class MrPlayer::KeyWorker : public juce::Thread {
public:
    explicit KeyWorker(MrPlayer& p) : juce::Thread("SingMode key shift"), owner(p) {}
    void run() override
    {
        uint32_t seen = 0;
        while (!threadShouldExit()) {
            const uint32_t job = owner.keyJob.load();
            if (job == seen) { wait(-1); continue; }
            seen = job;
            owner.renderKeyJob(job, [this, job] { return threadShouldExit() || owner.keyJob.load() != job; });
            if (owner.worker) owner.worker->notify();
        }
    }

private:
    MrPlayer& owner;
};

MrPlayer::MrPlayer(bool withThread)
    : ring(std::make_unique<std::array<Chunk, numChunks>>())
{
    formats.registerBasicFormats();
    if (withThread) {
        worker = std::make_unique<Worker>(*this);
        worker->startThread(juce::Thread::Priority::normal);
        keyWorker = std::make_unique<KeyWorker>(*this);
        keyWorker->startThread(juce::Thread::Priority::low);
    }
}

MrPlayer::~MrPlayer()
{
    if (keyWorker) {
        keyWorker->signalThreadShouldExit();
        keyJob.fetch_add(1);   // a running render sees this and stops
        keyWorker->notify();
        keyWorker->stopThread(5000);
    }
    if (worker) worker->stopThread(2000);
}

// ------------------------------------------------------------------ key shift
void MrPlayer::setKeyShift(int semitones)
{
    semitones = juce::jlimit(-12, 12, semitones);
    if (keyTarget.exchange(semitones) == semitones) return;
    requestKeyJob();
}

void MrPlayer::requestKeyJob()
{
    keyJob.fetch_add(1);
    if (keyWorker) keyWorker->notify();
    if (worker) worker->notify();
}

// The streaming core of a key shift: reads the source block by block (nothing is decoded whole), and hands
// each output block on at its place in the source's own timeline (the shifter's delay is cut off, its tail
// flushed with silence), so the result has exactly n frames.
//   read(dst, pos, count): fill dst[0 .. count) with source frames pos ...
//   write(src, offset, idx, count): src[offset .. offset + count) are result frames idx ...
using ShiftRead = std::function<void(juce::AudioBuffer<float>&, juce::int64, int)>;
using ShiftWrite = std::function<void(const juce::AudioBuffer<float>&, int, juce::int64, int)>;
static bool shiftStream(double sampleRate, int ch, juce::int64 n, int semitones, const ShiftRead& read, const ShiftWrite& write,
                        const std::function<bool()>& cancelled)
{
    constexpr int block = 4096;
    singdsp::MusicShifter ms;
    ms.prepare(sampleRate, ch, block);
    ms.setSemitones(semitones);
    const int lat = juce::jmax(0, ms.latencySamples());
    juce::AudioBuffer<float> src(ch, block), dst(ch, block);
    const juce::int64 total = n + lat;   // the delay's worth of silence flushes the tail
    for (juce::int64 pos = 0; pos < total; pos += block) {
        if (cancelled && cancelled()) return false;
        const int m = (int) juce::jmin<juce::int64>(block, total - pos);
        src.clear();
        if (pos < n) read(src, pos, (int) juce::jmin<juce::int64>(m, n - pos));
        ms.process(src.getArrayOfReadPointers(), dst.getArrayOfWritePointers(), m);
        // output sample pos + k is input sample pos + k - lat
        const int first = (int) juce::jlimit<juce::int64>(0, m, lat - pos);
        const juce::int64 idx = pos + first - lat;
        const int count = (int) juce::jmin<juce::int64>(m - first, n - idx);
        if (count > 0) write(dst, first, idx, count);
    }
    return true;
}

bool MrPlayer::shiftBuffer(const juce::AudioBuffer<float>& in, juce::AudioBuffer<float>& out, double sampleRate, int semitones,
                           const std::function<bool()>& cancelled)
{
    const int ch = juce::jlimit(1, 2, in.getNumChannels());
    const int n = in.getNumSamples();
    out.setSize(ch, n, false, true, false);
    out.clear();
    return shiftStream(
        sampleRate, ch, n, semitones,
        [&in, ch](juce::AudioBuffer<float>& dst, juce::int64 pos, int count) {
            for (int c = 0; c < ch; ++c) dst.copyFrom(c, 0, in, c, (int) pos, count);
        },
        [&out, ch](const juce::AudioBuffer<float>& src, int offset, juce::int64 idx, int count) {
            for (int c = 0; c < ch; ++c) out.copyFrom(c, (int) idx, src, c, offset, count);
        },
        cancelled);
}

// plays a Pcm16 copy like a file (stereo)
class Pcm16Source : public juce::PositionableAudioSource {
public:
    explicit Pcm16Source(const MrPlayer::Pcm16& p) : pcm(p) {}
    void prepareToPlay(int, double) override {}
    void releaseResources() override {}
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override
    {
        auto* l = info.buffer->getWritePointer(0, info.startSample);
        auto* r = info.buffer->getNumChannels() > 1 ? info.buffer->getWritePointer(1, info.startSample) : nullptr;
        for (int i = 0; i < info.numSamples; ++i, ++pos) {
            float a = 0.0f, b = 0.0f;
            if (pos >= 0 && pos < pcm.frames) {
                a = (float) pcm.data[(size_t) (pos * 2)] * MrPlayer::Pcm16::toFloat;
                b = (float) pcm.data[(size_t) (pos * 2 + 1)] * MrPlayer::Pcm16::toFloat;
            }
            if (r != nullptr) { l[i] = a; r[i] = b; }
            else l[i] = 0.5f * (a + b);
        }
    }
    void setNextReadPosition(juce::int64 p) override { pos = p; }
    juce::int64 getNextReadPosition() const override { return pos; }
    juce::int64 getTotalLength() const override { return pcm.frames; }
    bool isLooping() const override { return false; }

private:
    const MrPlayer::Pcm16& pcm;
    juce::int64 pos = 0;
};

void MrPlayer::renderKeyJob(uint32_t job, const std::function<bool()>& stop)
{
    auto res = std::make_unique<KeyResult>();
    {
        const juce::ScopedLock sl(pendingLock);
        res->mr = pendingFile;
        res->harm = pendingHarmony;
    }
    res->semitones = keyTarget.load();
    if (res->semitones != 0 && res->mr != juce::File()) {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        auto open = [&fm](const juce::File& f) {
            std::unique_ptr<juce::AudioFormatReader> reader(f == juce::File() ? nullptr : fm.createReaderFor(f));
            if (reader != nullptr && (reader->sampleRate <= 0 || reader->lengthInSamples <= 0)) reader.reset();   // reported by the reader thread
            return reader;
        };
        auto tooLong = [](const std::unique_ptr<juce::AudioFormatReader>& r) {
            return r != nullptr && (double) r->lengthInSamples / r->sampleRate > kMaxShiftSeconds;
        };
        // both limits first (nothing is made for a song that cannot be moved), then one track after the other:
        // the file is read block by block straight into the 16-bit copy (no whole decoded buffer)
        auto render = [&](std::unique_ptr<juce::AudioFormatReader> reader, std::shared_ptr<const Pcm16>& outBuf, double& rate) {
            if (reader == nullptr) return true;
            rate = reader->sampleRate;
            const juce::int64 n = reader->lengthInSamples;
            auto pcm = std::make_shared<Pcm16>();
            pcm->frames = n;
            pcm->data.assign((size_t) (n * 2), 0);
            auto* rd = reader.get();
            const bool done = shiftStream(
                rate, 2, n, res->semitones,
                [rd](juce::AudioBuffer<float>& dst, juce::int64 pos, int count) { rd->read(&dst, 0, count, pos, true, true); },   // mono: both sides
                [&pcm](const juce::AudioBuffer<float>& src, int offset, juce::int64 idx, int count) {
                    for (int k = 0; k < count; ++k)
                        for (int c = 0; c < 2; ++c) pcm->set(idx + k, c, src.getSample(c, offset + k));
                },
                stop);
            if (!done) return false;   // cancelled: the partial copy goes with this function
            outBuf = std::move(pcm);
            return true;
        };
        auto mrReader = open(res->mr);
        if (tooLong(mrReader) || tooLong(open(res->harm))) {
            res->tooLong = true;
        } else {
            if (!render(std::move(mrReader), res->mrBuf, res->mrRate)) return;
            if (!render(open(res->harm), res->harmBuf, res->harmRate)) return;
            if (res->mrBuf != nullptr) keyRenders.fetch_add(1);
        }
    }
    if (stop()) return;
    const juce::ScopedLock sl(pendingLock);
    keyReady = std::move(res);
    juce::ignoreUnused(job);
}

bool MrPlayer::takeKeyResult()
{
    std::unique_ptr<KeyResult> r;
    {
        const juce::ScopedLock sl(pendingLock);
        if (keyReady == nullptr) return false;
        // made for a file that is still waiting to be loaded: keep it for after the load
        if (keyReady->mr != currentFile || keyReady->harm != currentHarmony) {
            if (keyReady->mr == pendingFile && keyReady->harm == pendingHarmony && loadReq.load() != loadSeen) return false;
            keyReady.reset();
            return false;
        }
        r = std::move(keyReady);
    }
    if (r->semitones != keyTarget.load()) return false;   // already outdated: a newer job is coming
    keyTooLong.store(r->tooLong);
    if (r->tooLong) return false;
    if (r->semitones == keyApplied.load()) return false;

    // the new sources, on the same timeline as the old ones
    Track nm, nh;
    auto make = [this](Track& t, const juce::File& f, const std::shared_ptr<const Pcm16>& buf, double rate) {
        if (f == juce::File()) return;
        if (buf == nullptr) { openTrack(t, f); return; }   // 0 semitones: the file itself
        t.memory = buf;
        t.rate = rate;
        t.total = buf->frames;
        t.source = std::make_unique<Pcm16Source>(*buf);
    };
    make(nm, r->mr, r->mrBuf, r->mrRate);
    if (harmonyLoaded.load()) make(nh, r->harm, r->harmBuf, r->harmRate);
    if (nm.source == nullptr) return false;

    const double rate = outRate.load();
    const double at = baseSec + (double) producedFrames / rate;
    const bool fresh = producedFrames == 0;
    if (!fresh) {   // crossfade from what is playing now
        mrOld = std::move(mrTrack);
        harmOld = std::move(harmTrack);
        xfadeLen = juce::jmax(1, juce::roundToInt(0.040 * rate));
        xfadeLeft = xfadeLen;
    }
    mrTrack = std::move(nm);
    harmTrack = std::move(nh);
    startTrack(mrTrack, at, rate);
    startTrack(harmTrack, at, rate);
    streamEnded = mrTrack.ended && harmTrack.ended;
    if (!wantPlaying.load()) {
        // paused (or not started): nothing of the queue is heard, so refill it from the same position in the
        // new key; the next play starts in it and the auto-tune key may follow at once
        const double here = posSec.load();
        rebuildResampler(here);
        keyHeard.store(r->semitones);
        keyHeardAt.store(here);
    }
    // published last: whoever sees the new key applied (keyBusy() false) also sees the queue already refilled
    // in it. Published first, a play pressed in between started on the old queue: the old key came out for a
    // moment and the heard key went back to it (the stopped-then-play test failed now and then)
    keyTooLong.store(false);
    keyApplied.store(r->semitones);
    return true;
}

// ------------------------------------------------------------------ control
void MrPlayer::load(const juce::File& f, const juce::File& harmonyFile)
{
    {
        const juce::ScopedLock sl(pendingLock);
        pendingFile = f;
        pendingHarmony = harmonyFile;
    }
    wantPlaying.store(false);
    loadReq.fetch_add(1);
    if (keyTarget.load() != 0) requestKeyJob();   // the new files in the wanted key (the original plays meanwhile)
    if (worker) worker->notify();
}

void MrPlayer::unload() { load(juce::File(), juce::File()); }

void MrPlayer::play()
{
    if (!loaded.load()) return;
    if (finished.exchange(false)) seekSeconds(0.0);
    wantPlaying.store(true);
}

void MrPlayer::pause() { wantPlaying.store(false); }

void MrPlayer::stop()
{
    wantPlaying.store(false);
    seekSeconds(0.0);
}

void MrPlayer::seekSeconds(double seconds)
{
    const double len = lenSec.load();
    seconds = juce::jlimit(0.0, juce::jmax(0.0, len), seconds);
    seekTargetSec.store(seconds);
    posSec.store(seconds);
    finished.store(false);
    seekReq.fetch_add(1);
    if (worker) worker->notify();
}

juce::String MrPlayer::title() const
{
    const juce::ScopedLock sl(pendingLock);
    return currentTitle;
}

juce::File MrPlayer::file() const
{
    const juce::ScopedLock sl(pendingLock);
    return currentFile;
}

void MrPlayer::setOutputRate(double sampleRate)
{
    if (sampleRate <= 0) return;
    if (std::abs(outRate.load() - sampleRate) < 1.0e-6) return;
    outRate.store(sampleRate);
    rateReq.fetch_add(1);
    if (worker) worker->notify();
}

int MrPlayer::bufferedChunks() const
{
    return (int) (head.load() - tail.load());
}

// ------------------------------------------------------------------ background
bool MrPlayer::openTrack(Track& t, const juce::File& f)
{
    t.reset();
    if (!f.existsAsFile()) return false;
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(f));
    if (reader == nullptr || reader->sampleRate <= 0 || reader->lengthInSamples <= 0) return false;
    t.rate = reader->sampleRate;
    t.total = reader->lengthInSamples;
    t.source = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
    return true;
}

void MrPlayer::startTrack(Track& t, double startSec, double rate)
{
    if (t.source == nullptr) return;
    t.resampler = std::make_unique<juce::ResamplingAudioSource>(t.source.get(), false, 2);
    t.resampler->setResamplingRatio(t.rate / rate);
    t.resampler->prepareToPlay(chunkFrames, rate);
    const auto pos = (juce::int64) std::floor(startSec * t.rate + 0.5);
    t.source->setNextReadPosition(pos);
    t.ended = pos >= t.total;
}

void MrPlayer::readTrack(Track& t, float* l, float* r)
{
    if (t.source == nullptr || t.resampler == nullptr || t.ended) {
        std::memset(l, 0, sizeof(float) * chunkFrames);
        std::memset(r, 0, sizeof(float) * chunkFrames);
        return;
    }
    scratch.clear();
    juce::AudioSourceChannelInfo info(&scratch, 0, chunkFrames);
    t.resampler->getNextAudioBlock(info);
    std::memcpy(l, scratch.getReadPointer(0), sizeof(float) * chunkFrames);
    std::memcpy(r, scratch.getReadPointer(1), sizeof(float) * chunkFrames);
    if (t.source->getNextReadPosition() >= t.total) t.ended = true;
}

void MrPlayer::rebuildResampler(double startSec)
{
    mrOld.reset();   // a seek ends a key crossfade (nothing of the old sound is left to hear)
    harmOld.reset();
    xfadeLeft = 0;
    const double rate = outRate.load();
    startTrack(mrTrack, startSec, rate);
    startTrack(harmTrack, startSec, rate);
    baseSec = startSec;
    producedFrames = 0;
    streamEnded = mrTrack.ended && harmTrack.ended;
    curGen = ++genCounter;
    streamGen.store(curGen, std::memory_order_release);
}

void MrPlayer::service()
{
    const uint32_t lr = loadReq.load();
    if (lr != loadSeen) {
        loadSeen = lr;
        juce::File f, h;
        {
            const juce::ScopedLock sl(pendingLock);
            f = pendingFile;
            h = pendingHarmony;
        }
        mrTrack.reset();
        harmTrack.reset();
        mrOld.reset();
        harmOld.reset();
        xfadeLeft = 0;
        keyApplied.store(0);   // the files themselves first; a key-shifted copy replaces them when ready
        keyHeard.store(0);
        keyHeardAt.store(-1.0);
        keyTooLong.store(false);
        streamEnded = true;
        loaded.store(false);
        finished.store(false);
        harmonyLoaded.store(false);
        posSec.store(0.0);
        lenSec.store(0.0);

        if (!openTrack(mrTrack, f)) {
            loadError.store(f != juce::File());  // an empty file is "unloaded", not an error
            harmonyError.store(false);
            const juce::ScopedLock sl(pendingLock);
            currentFile = juce::File();
            currentHarmony = juce::File();
            currentTitle = {};
        } else {
            const bool hOk = h != juce::File() && openTrack(harmTrack, h);
            harmonyLoaded.store(hOk);
            harmonyError.store(h != juce::File() && !hOk);
            double len = (double) mrTrack.total / mrTrack.rate;
            if (hOk) len = juce::jmax(len, (double) harmTrack.total / harmTrack.rate);
            lenSec.store(len);
            {
                const juce::ScopedLock sl(pendingLock);
                currentFile = f;
                currentHarmony = h;
                currentTitle = f.getFileNameWithoutExtension();
            }
            loadError.store(false);
            seekSeen = seekReq.load();
            rateSeen = rateReq.load();
            rebuildResampler(0.0);
            loaded.store(true);
        }
    }

    if (mrTrack.source == nullptr) return;

    // offline (no threads): render a key shift right here, then swap
    if (keyWorker == nullptr) {
        const uint32_t job = keyJob.load();
        if (job != keyJobSeen) {
            keyJobSeen = job;
            renderKeyJob(job, [] { return false; });
        }
    }

    const uint32_t rr = rateReq.load();
    const uint32_t sr = seekReq.load();
    if (sr != seekSeen) {
        seekSeen = sr;
        rateSeen = rr;
        rebuildResampler(seekTargetSec.load());
    } else if (rr != rateSeen) {
        rateSeen = rr;
        rebuildResampler(posSec.load());
    }

    takeKeyResult();

    const double rate = outRate.load();
    while (!streamEnded) {
        const uint32_t hd = head.load(std::memory_order_relaxed);
        if (hd - tail.load(std::memory_order_acquire) >= (uint32_t) numChunks) break;

        auto& c = (*ring)[hd % numChunks];
        readTrack(mrTrack, c.l, c.r);
        readTrack(harmTrack, c.hl, c.hr);
        if (xfadeLeft > 0) {   // key swap: the old sound fades out over xfadeLen frames, the new one in
            readTrack(mrOld, oldL.data(), oldR.data());
            readTrack(harmOld, oldHL.data(), oldHR.data());
            // fixed equal-power crossfade (sin/cos over 40 ms): two different keys add as powers on average,
            // so the level holds; they beat for a moment like any two pitches, which is normal
            const int m = juce::jmin(xfadeLeft, chunkFrames);
            const int startDone = xfadeLen - xfadeLeft;
            auto mix = [&](float* nl, float* nr, const float* ol, const float* orr) {
                for (int i = 0; i < m; ++i) {   // the rest of the chunk is the new sound only
                    const double th = juce::MathConstants<double>::halfPi * (double) (startDone + i + 1) / (double) (xfadeLen + 1);
                    const float a = (float) std::cos(th), b = (float) std::sin(th);
                    nl[i] = nl[i] * b + ol[i] * a;
                    nr[i] = nr[i] * b + orr[i] * a;
                }
            };
            mix(c.l, c.r, oldL.data(), oldR.data());
            mix(c.hl, c.hr, oldHL.data(), oldHR.data());
            xfadeLeft -= m;
            if (xfadeLeft == 0) { mrOld.reset(); harmOld.reset(); }
        }
        c.frames = chunkFrames;
        c.gen = curGen;
        c.startSec = baseSec + (double) producedFrames / rate;
        c.key = keyApplied.load();
        producedFrames += chunkFrames;
        c.eof = mrTrack.ended && harmTrack.ended;
        if (c.eof) streamEnded = true;
        head.store(hd + 1, std::memory_order_release);
    }
}
// ------------------------------------------------------------------ audio thread
void MrPlayer::read(float* left, float* right, int n, float* harmLeft, float* harmRight)
{
    const uint32_t desired = streamGen.load(std::memory_order_acquire);
    const bool want = wantPlaying.load(std::memory_order_relaxed);
    const double rate = outRate.load(std::memory_order_relaxed);
    const float step = (float) (1.0 / (0.010 * rate));  // 10 ms fades
    double pos = -1.0;
    bool underrun = false;

    for (int i = 0; i < n; ++i) {
        if (gain <= 0.0f && playGen != desired) {
            playGen = desired;
            chunkOffset = 0;
        }
        const float target = (want && playGen == desired && !finished.load(std::memory_order_relaxed)) ? 1.0f : 0.0f;
        gain = target > gain ? juce::jmin(target, gain + step) : juce::jmax(target, gain - step);

        if (gain <= 0.0f && target <= 0.0f) {
            left[i] = 0.0f;
            right[i] = 0.0f;
            if (harmLeft) harmLeft[i] = 0.0f;
            if (harmRight) harmRight[i] = 0.0f;
            continue;
        }

        float fl = 0.0f, fr = 0.0f, hl = 0.0f, hr = 0.0f;
        bool got = false;
        for (;;) {
            const uint32_t t = tail.load(std::memory_order_relaxed);
            if (t == head.load(std::memory_order_acquire)) {
                underrun = true;
                break;
            }
            auto& c = (*ring)[t % numChunks];
            if (c.gen != playGen) {
                if ((int32_t) (c.gen - playGen) < 0) {  // stale chunk from before a seek/load
                    tail.store(t + 1, std::memory_order_release);
                    chunkOffset = 0;
                    continue;
                }
                break;  // newer stream; wait for the switch
            }
            if (chunkOffset >= c.frames) {
                tail.store(t + 1, std::memory_order_release);
                chunkOffset = 0;
                if (c.eof) {
                    finished.store(true);
                    wantPlaying.store(false);
                    break;
                }
                continue;
            }
            if (c.key != keyHeard.load(std::memory_order_relaxed)) {   // the first sample of a moved (or restored) sound
                keyHeard.store(c.key, std::memory_order_relaxed);
                keyHeardAt.store(c.startSec + (double) chunkOffset / rate, std::memory_order_relaxed);
            }
            fl = c.l[chunkOffset];
            fr = c.r[chunkOffset];
            hl = c.hl[chunkOffset];
            hr = c.hr[chunkOffset];
            pos = c.startSec + (double) chunkOffset / rate;
            ++chunkOffset;
            got = true;
            break;
        }
        left[i] = got ? fl * gain : 0.0f;
        right[i] = got ? fr * gain : 0.0f;
        if (harmLeft) harmLeft[i] = got ? hl * gain : 0.0f;
        if (harmRight) harmRight[i] = got ? hr * gain : 0.0f;
    }

    if (pos >= 0.0) posSec.store(pos, std::memory_order_relaxed);
    if (underrun && want) underrunCount.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace sm
