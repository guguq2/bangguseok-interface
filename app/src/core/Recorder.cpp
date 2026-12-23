#include "core/Recorder.h"

#include "core/Settings.h"

namespace sm {

Recorder::Recorder(RecordTap& t) : juce::Thread("SingMode recorder"), tap(t)
{
    freeBytes = [](const juce::File& f) { return f.getBytesFreeOnVolume(); };
}

Recorder::~Recorder()
{
    stop();
}

juce::File Recorder::defaultFolderFor(const juce::File& music, const juce::File& home, const juce::StringArray& oneDriveRoots)
{
    bool inOneDrive = false;
    for (const auto& root : oneDriveRoots) {
        if (root.trim().isEmpty() || !juce::File::isAbsolutePath(root.trim())) continue;
        const juce::File r(root.trim());
        inOneDrive = inOneDrive || music == r || music.isAChildOf(r);
    }
    const auto base = (music == juce::File() || inOneDrive) ? home : music;
    const auto current = base.getChildFile(K("방구석오인페 녹음"));
    const auto legacy = base.getChildFile(K("노래모드 녹음"));
    return !current.isDirectory() && legacy.isDirectory() ? legacy : current;
}

juce::File Recorder::defaultFolder()
{
    juce::StringArray roots;
    for (const char* v : { "OneDrive", "OneDriveConsumer", "OneDriveCommercial" })
        roots.add(juce::SystemStats::getEnvironmentVariable(v, {}));
    return defaultFolderFor(juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                            juce::File::getSpecialLocation(juce::File::userHomeDirectory), roots);
}

// keeps letters (any language), digits, spaces and - _ ( ) . ; drops what Windows forbids
juce::String Recorder::cleanName(const juce::String& s)
{
    juce::String out;
    for (auto p = s.getCharPointer(); !p.isEmpty(); ++p) {
        const auto c = *p;
        if (c < 32 || juce::String("<>:\"/\\|?*").containsChar(c)) continue;
        out << juce::String::charToString(c);
    }
    while (out.contains("  ")) out = out.replace("  ", " ");
    out = out.trim();
    if (out.length() > 40) out = out.substring(0, 40).trim();
    while (out.endsWithChar('.') || out.endsWithChar(' ')) out = out.dropLastCharacters(1);
    return out;
}

juce::String Recorder::folderName(juce::Time t, const juce::String& songName)
{
    auto name = t.formatted("%Y-%m-%d_%H%M%S");
    const auto song = cleanName(songName);
    if (song.isNotEmpty()) name << "_" << song;
    return name;
}

juce::int64 Recorder::maxFrames() const
{
    if (maxFramesForTest > 0) return maxFramesForTest;
    // stop well before a WAV's 4 GB size field runs out (largest file: stereo 24-bit = 6 bytes a frame)
    const juce::int64 byBytes = (0xFFFFFFFFLL - 16LL * 1024 * 1024) / 6;
    const juce::int64 byTime = (juce::int64) (3.0 * 3600.0 * rate);   // about 3 hours
    return juce::jmin(byBytes, byTime);
}

// the mix is what was sent (never above 1.0): 24-bit. The stems are 32-bit float so a voice turned
// up past 0 dBFS is kept whole (the mix is soft-clipped, the stems are not).
static std::unique_ptr<juce::AudioFormatWriter> makeWriter(const juce::File& f, double rate, int channels, bool asFloat)
{
    std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
    if (os == nullptr) return {};
    juce::WavAudioFormat wav;
    auto opts = juce::AudioFormatWriterOptions {}.withSampleRate(rate).withNumChannels(channels);
    opts = asFloat ? opts.withBitsPerSample(32).withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)
                   : opts.withBitsPerSample(24).withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::integral);
    return wav.createWriterFor(os, opts);
}

juce::String Recorder::start(const juce::File& baseFolder, const juce::String& songName, bool withStems, double sampleRate,
                             juce::Time now)
{
    if (running) return {};
    lastNote = {};
    problem = false;
    lastSeconds = 0.0;
    written.store(0);
    autoStop.store(0);

    auto fail = [this](const juce::String& why) {
        lastNote = why;
        problem = true;
        wMix.reset(); wVoice.reset(); wRaw.reset(); wBack.reset();
        return why;
    };
    if (!baseFolder.isDirectory() && !baseFolder.createDirectory()) return fail(K("녹음 폴더에 쓸 수 없습니다"));
    if (freeBytes && freeBytes(baseFolder) < kMinFreeBytes) return fail(K("디스크 공간이 500MB 보다 적음"));

    rate = sampleRate > 0 ? sampleRate : 48000.0;
    stems = withStems;
    auto d = baseFolder.getChildFile(folderName(now, songName));
    for (int i = 2; d.exists() && i < 100; ++i) d = baseFolder.getChildFile(folderName(now, songName) + "_" + juce::String(i));
    if (!d.createDirectory()) return fail(K("녹음 폴더에 쓸 수 없습니다"));
    dir = d;

    wMix = makeWriter(dir.getChildFile(K("믹스.wav")), rate, 2, false);
    if (stems) {
        wVoice = makeWriter(dir.getChildFile(K("목소리.wav")), rate, 2, true);
        wRaw = makeWriter(dir.getChildFile(K("생목소리.wav")), rate, 1, true);
        wBack = makeWriter(dir.getChildFile(K("반주.wav")), rate, 2, true);
    }
    if (wMix == nullptr || (stems && (wVoice == nullptr || wRaw == nullptr || wBack == nullptr)))
        return fail(K("녹음 폴더에 쓸 수 없습니다"));

    running = true;
    tap.arm();          // the audio thread starts pushing from its next block
    startThread();
    return {};
}

void Recorder::run()
{
    constexpr int chunk = 4096;
    std::vector<float> buf((size_t) RecordTap::kChannels * chunk);
    float* ch[RecordTap::kChannels];
    for (int c = 0; c < RecordTap::kChannels; ++c) ch[c] = buf.data() + (size_t) c * chunk;
    const juce::int64 limit = maxFrames();
    double lastSpaceCheck = 0.0;
    bool writeOk = true;

    for (;;) {
        if (const int stall = writerStallMs.load(); stall > 0) juce::Thread::sleep(stall);   // tests only
        const int n = tap.pop(ch, chunk);
        if (n > 0 && writeOk) {
            const juce::int64 room = limit - written.load();
            const int take = (int) juce::jmin<juce::int64>(n, juce::jmax<juce::int64>(0, room));
            if (take > 0) {
                const float* mix[2] = { ch[RecordTap::MixL], ch[RecordTap::MixR] };
                writeOk = wMix->writeFromFloatArrays(mix, 2, take);
                if (stems && writeOk) {
                    const float* v[2] = { ch[RecordTap::VoiceL], ch[RecordTap::VoiceR] };
                    const float* r[1] = { ch[RecordTap::Raw] };
                    const float* b[2] = { ch[RecordTap::BackL], ch[RecordTap::BackR] };
                    writeOk = wVoice->writeFromFloatArrays(v, 2, take) && wRaw->writeFromFloatArrays(r, 1, take)
                           && wBack->writeFromFloatArrays(b, 2, take);
                }
                written.fetch_add(take);
            }
            if (!writeOk) { autoStop.store(3); tap.disarm(); }
            else if (written.load() >= limit && autoStop.load() == 0) { autoStop.store(2); tap.disarm(); }
        }
        // disk space: about once a second
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (now - lastSpaceCheck > 1000.0) {
            lastSpaceCheck = now;
            if (freeBytes && freeBytes(dir) < kMinFreeBytes && autoStop.load() == 0) { autoStop.store(1); tap.disarm(); }
        }
        if (n == 0) {
            // done once asked to stop and the audio thread no longer pushes and nothing is left
            if (threadShouldExit() && tap.queued() == 0) break;
            wait(5);
        }
    }
    // closing the writers completes the WAV headers
    wMix.reset();
    wVoice.reset();
    wRaw.reset();
    wBack.reset();
}

void Recorder::finish(const juce::String& why, bool isProblem)
{
    if (!running) return;
    tap.disarm();
    // wait until the audio thread has seen it (a stopped device never answers: give up after 300 ms)
    for (int i = 0; i < 150 && tap.audioSeesArmed(); ++i) juce::Thread::sleep(2);
    signalThreadShouldExit();
    notify();
    waitForThreadToExit(-1);
    running = false;
    lastSeconds = (double) written.load() / rate;
    lastNote = why;
    problem = isProblem;
    if (tap.dropEventCount() > 0) {
        lastNote = (lastNote.isNotEmpty() ? lastNote + " · " : juce::String()) + K("끊김 ") + juce::String(tap.dropEventCount()) + K("회");
        problem = true;
    }
}

void Recorder::stop()
{
    finish({}, false);
}

bool Recorder::service()
{
    if (!running) return false;
    // short: the main window has one ~170 px line for it (next to "폴더 열기")
    if (tap.interrupted.load()) { finish(K("장치가 바뀌어 멈춤"), true); return true; }
    switch (autoStop.load()) {
        case 1: finish(K("디스크 공간 부족으로 멈춤"), true); return true;
        case 2: finish(K("3시간 한도로 멈춤"), true); return true;
        case 3: finish(K("저장 실패로 멈춤"), true); return true;
        default: break;
    }
    return false;
}

double Recorder::seconds() const
{
    if (!running) return lastSeconds;
    return (double) tap.totalFrames() / rate;
}

juce::StringArray Recorder::fileNames() const
{
    juce::StringArray s;
    s.add(K("믹스.wav"));
    if (stems) { s.add(K("목소리.wav")); s.add(K("생목소리.wav")); s.add(K("반주.wav")); }
    return s;
}

}  // namespace sm
