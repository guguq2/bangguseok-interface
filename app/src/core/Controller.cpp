#include "core/Controller.h"
#include "core/ToneTilt.h"

#include "platform/Win32Util.h"

namespace sm {

Controller::Controller(bool open, juce::File settingsFile, juce::File songs)
    : file(std::move(settingsFile)), songsFile(std::move(songs)), openAudio(open)
{
    if (file != juce::File()) s = AppSettings::loadFrom(file);
    if (songsFile != juce::File()) {
        bool broken = false;
        if (!lib.load(songsFile, &broken) && broken) {
            // keep the unreadable file next to it (never deleted) and start a new list
            const auto keep = songsFile.getSiblingFile("songs.broken.json");
            songsFile.copyFileTo(keep);
            songsNote = K("곡 목록 파일이 깨져 새로 시작합니다");
        }
    }
    eng.applySettings(s);

    {
        io = std::make_unique<AudioIO>(eng);  // scanning names never opens a device
        io->onStatusChanged = [this] {
            duckTicks = 10;   // device restarted: new sessions
            // the main device went away while recording: close the files now (a restart is
            // caught by the engine itself, see SingEngine::prepare)
            if (rec.isRecording() && !io->status().mainOpen) {
                rec.stop();
                recLostNote = true;
            }
            sendChangeMessage();
        };

        // first run: sensible defaults from what is plugged in
        // send: VB-Cable whenever it is there and nothing usable is chosen yet
        const auto outs = io->outputNames();
        const auto cableIn = io->findCableInput();
        if (cableIn.isNotEmpty() && (s.outputName.isEmpty() || !outs.contains(s.outputName))) s.outputName = cableIn;
        const auto ins = io->inputNames();
        const auto cableOut = io->findCableOutput();
        if (cableOut.isNotEmpty() && (s.captureName.isEmpty() || !ins.contains(s.captureName))) s.captureName = cableOut;
        // microphone (only when none is saved): the Windows default recording device unless it is virtual
        // (Sonar, Voicemod, a cable, ...), then the first real one; never what hears our send
        if (s.inputName.isEmpty()) s.inputName = AudioIO::firstRunMicrophone(s.inputName, ins, io->defaultInputName(), s.outputName);
    }

    if (s.currentSongId.isNotEmpty() && lib.find(s.currentSongId) == nullptr) s.currentSongId = {};
    loadCurrentTrack();
    duckingPref = win::userDuckingPreference();   // read only

    startTimer(50);
}

Controller::~Controller()
{
    stopTimer();
    rec.stop();   // headers complete before the devices go
    capture.stop();
    eng.setLoopActive(false);
    if (io) io->close();
    if (saveCountdown >= 0) saveNow();
}

void Controller::settingsChanged(bool reopenDevices)
{
    // the feedback guard first: a cell, master or device just changed, the engine must not play the
    // program's sound back to a program that listens to it, not even until the next 2 s check
    if (io && openAudio) serviceRouting();
    eng.applySettings(s);
    eng.setLoopDelayMs(autoLoopDelayMs() + s.loopOffsetMs);   // the voice delay may have changed (voice changer)
    if (reopenDevices) openDevices();
    saveCountdown = 20;  // ~1 s after the last change
    sendChangeMessage();
}

void Controller::setAdvancedView(bool advanced)
{
    if (s.advancedView == advanced) return;
    s.advancedView = advanced;
    saveCountdown = 20;   // saved with the next settings write (~1 s), like any other change
    sendChangeMessage();
}

void Controller::saveNow()
{
    saveCountdown = -1;
    if (file != juce::File()) s.saveTo(file);
}

void Controller::setMode(Mode m)
{
    if (m == eng.mode()) return;
    eng.setMode(m);
    eng.setLoopDelayMs(autoLoopDelayMs() + s.loopOffsetMs);   // talk and sing have different voice delays
    sendChangeMessage();
}

void Controller::openMr(const juce::File& f)
{
    s.currentSongId = {};
    s.lastMrFile = f.getFullPathName();
    loadCurrentTrack();
    settingsChanged(false);
}

// ------------------------------------------------------------------ songs
void Controller::loadCurrentTrack()
{
    if (const auto* song = lib.find(s.currentSongId)) {
        // a missing file is shown in the list; the player simply reports it cannot open it
        loadedMr = song->mrFile;
        loadedHarmony = song->hasHarmony() ? song->harmonyFile : juce::String();
        eng.mr().setKeyShift(song->keyShift);   // before load: the new files are made in this key
        eng.mr().load(juce::File(song->mrFile), song->hasHarmony() ? juce::File(song->harmonyFile) : juce::File());
    } else if (s.lastMrFile.isNotEmpty() && juce::File(s.lastMrFile).existsAsFile()) {
        loadedMr = s.lastMrFile;
        loadedHarmony = {};
        eng.mr().setKeyShift(0);   // a single file has no key setting
        eng.mr().load(juce::File(s.lastMrFile));
    } else {
        loadedMr = loadedHarmony = {};
        eng.mr().setKeyShift(0);
        eng.mr().unload();
    }
}

void Controller::applySongKey(const Song& song, int shift)
{
    // the song's key/scale drive auto-tune and harmony; with a key shift the moved key.
    // "모든 음" (chromatic) has no key to move: only the files move.
    s.tune.key = song.scale == singdsp::Scale::Chromatic ? song.key : Song::effectiveKey(song.key, shift);
    s.tune.scale = song.scale;
    singdsp::applyScale(s.tune);
    tunedShift = shift;
}

void Controller::followHeardKey(bool force)
{
    const auto* song = currentSong();
    if (song == nullptr) return;
    auto& mr = eng.mr();
    // playing: what comes out now (an unfinished or cancelled value is never heard); stopped: the setting
    // (a song too long to move plays in its own key)
    const int shift = mr.keyRefused() ? 0 : mr.isPlaying() ? mr.keyShiftHeard() : song->keyShift;
    if (!force && shift == tunedShift) return;
    applySongKey(*song, shift);
    settingsChanged(false);
}

void Controller::setSongKeyShift(const juce::String& id, int shift)
{
    auto* song = lib.find(id);
    if (song == nullptr) return;
    shift = Song::clampKeyShift(shift);
    if (song->keyShift == shift) return;
    song->keyShift = shift;
    saveSongs();
    if (id == s.currentSongId) {
        eng.mr().setKeyShift(shift);   // the playing sound changes when the new copy is ready
        // stopped: the auto-tune key follows at once (the next play starts in the new key);
        // playing: it waits for the moved sound to come out (timer -> followHeardKey)
        if (!eng.mr().isPlaying()) followHeardKey(true);
        sendChangeMessage();
    } else {
        sendChangeMessage();
    }
}

void Controller::saveSongs()
{
    if (songsFile != juce::File()) lib.save(songsFile);
}

void Controller::selectSong(const juce::String& id)
{
    const auto* song = lib.find(id);
    if (song == nullptr) return;
    s.currentSongId = id;
    applySongKey(*song, song->keyShift);   // loading stops playback: the song starts in its set key
    loadCurrentTrack();
    settingsChanged(false);
}

void Controller::songEdited(const juce::String& id)
{
    saveSongs();
    if (id != s.currentSongId) { sendChangeMessage(); return; }
    const auto* song = lib.find(id);
    if (song == nullptr) return;
    const juce::String harm = song->hasHarmony() ? song->harmonyFile : juce::String();
    if (song->mrFile == loadedMr && harm == loadedHarmony) {
        // same files (title, key or key shift changed): keep playing, only follow the key
        eng.mr().setKeyShift(song->keyShift);
        followHeardKey(true);   // the (maybe new) song key with the shift being heard
        return;
    }
    selectSong(id);
}

void Controller::removeSong(const juce::String& id)
{
    lib.remove(id);
    saveSongs();
    if (id == s.currentSongId) {
        s.currentSongId = {};
        loadCurrentTrack();
        settingsChanged(false);
    } else {
        sendChangeMessage();
    }
}

// ------------------------------------------------------------------ other program's sound
void Controller::setLoopApp(const juce::String& exe)
{
    if (win::isExcludedApp(exe)) {
        loopNote = K("디스코드·방구석오인페 소리는 보낼 수 없습니다");
        sendChangeMessage();
        return;
    }
    s.loopApp = exe;
    capture.stop();
    eng.setLoopActive(false);
    loopTicks = 1000;   // look at it on the next tick
    loopNote = {};
    settingsChanged(false);
}

double Controller::autoLoopDelayMs() const
{
    // the user sings along with what they hear, so the voice reaches the other side late by
    // the microphone input latency + processing; the captured sound is held back as much
    const auto li = latency();
    return li.inputMs + li.processMs;
}

LoopStatus Controller::loopStatus() const
{
    LoopStatus ls;
    ls.wanted = s.loopApp.isNotEmpty();
    ls.capturing = capture.state() == win::ProcessLoopback::State::Running;
    ls.autoDelayMs = autoLoopDelayMs();
    ls.appliedMs = eng.loopAppliedDelayMs();
    ls.duckingWarning = duckingPref != 3;   // Windows may lower the captured program during a call
    if (!ls.wanted) ls.note = {};
    else if (!openAudio) ls.note = K("소리 꺼짐");
    else if (loopNote.isNotEmpty()) ls.note = loopNote;
    else if (ls.capturing) ls.note = capture.secondsSinceSound() > 2.0 ? K("조용함") : K("잡는 중");
    else ls.note = K("기다리는 중");
    return ls;
}

void Controller::serviceLoop()
{
    duckingPref = duckingOverride >= 0 ? duckingOverride : win::userDuckingPreference();   // read only: the user may change it in Windows meanwhile
    eng.setLoopDelayMs(autoLoopDelayMs() + s.loopOffsetMs);
    if (!openAudio) return;
    serviceRouting();
    using St = win::ProcessLoopback::State;
    if (s.loopApp.isEmpty()) {
        if (capture.state() != St::Off) capture.stop();
        eng.setLoopActive(false);
        return;
    }
    const auto st = capture.state();
    if (st == St::Running) {
        eng.setLoopActive(true);
        if (loopNote.isNotEmpty()) { loopNote = {}; sendChangeMessage(); }
        return;
    }
    if (st == St::Starting) return;
    // off, ended (program closed) or failed: find the program again and capture it anew
    eng.setLoopActive(false);
    const auto pid = win::findAppPid(s.loopApp);
    const auto before = loopNote;
    if (pid == 0) {
        loopNote = K("프로그램이 꺼져 있습니다");
    } else {
        if (st == St::Failed) loopNote = capture.error();
        capture.start(pid, [this](const float* l, const float* r, int n) { eng.loopFifo().push(l, r, n); });
    }
    if (loopNote != before) sendChangeMessage();
}

void Controller::serviceRouting()
{
    const auto ins = io ? io->inputNames() : juce::StringArray();
    bool changed = false;
    for (int b = 0; b < kRouteBuses; ++b) {
        // the captured program listens to what this bus plays (e.g. OBS or a browser call hearing
        // CABLE Output while B1 plays into CABLE Input): its sound would come back to itself, louder
        // each round. Keep the program's sound off that bus while that is so.
        bool block = false;
        const auto dev = route::busDevice(s, b);
        if (s.loopApp.isNotEmpty() && dev.isNotEmpty() && route::cellOn(s, SrcProg, b)) {
            const auto cap = AudioIO::findLoopCapture(ins, dev);
            if (cap.isNotEmpty())
                for (auto& e : win::activeSessionsOnEndpoint(cap, true))
                    if (e.fromFirstOccurrenceOf(" ", false, false).equalsIgnoreCase(s.loopApp)) block = true;
        }
        if (block != progBlock[(size_t) b]) changed = true;
        progBlock[(size_t) b] = block;
        eng.setProgramBlocked(b, block);
        // what kind of device an A bus is (a loudspeaker with the voice on can ring)
        if (!route::isSend(b) && dev != formFactorOf[(size_t) b]) {
            formFactorOf[(size_t) b] = dev;
            formFactor[(size_t) b] = dev.isNotEmpty() ? win::endpointFormFactor(dev) : -1;
            changed = true;
        }
    }
    if (changed) sendChangeMessage();
}

std::array<BusStatus, kRouteBuses> Controller::busStatus() const
{
    std::array<BusStatus, kRouteBuses> out;
    const auto st = deviceStatus();
    for (int b = 0; b < kRouteBuses; ++b) {
        auto& o = out[(size_t) b];
        o.device = route::busDevice(s, b);
        o.open = st.busOpen[b];
        o.rate = st.busRate[b];
        o.buffer = st.busBuffer[b];
        o.progBlocked = progBlock[(size_t) b];
        o.speakerVoice = !route::isSend(b) && formFactor[(size_t) b] == 1 && route::cellOn(s, SrcVoice, b);
        if (route::isSend(b)) {
            if (o.device.isNotEmpty() && openAudio && !st.hasOutput) o.note = st.mainError.isNotEmpty() ? st.mainError : K("닫혀 있음");
        } else {
            const auto& br = eng.busBridge(b);
            if (o.open && o.rate > 0) {
                o.bridgeMs = 1000.0 * (br.targetFrames() + o.buffer) / o.rate;
                o.ppm = br.ratioAdjust() * 1.0e6f;
                o.dropouts = br.dropoutCount();
            }
            if (o.device.isNotEmpty() && !o.open) {
                o.note = st.busError[b].isNotEmpty() ? st.busError[b] : (openAudio ? K("닫혀 있음") : juce::String());
                o.problem = st.busError[b].isNotEmpty();
            }
        }
        if (o.note.isEmpty() && o.progBlocked) {
            o.note = K("잡은 프로그램이 이 소리를 들어서 잡은 소리를 뺐습니다");
            o.problem = true;
        }
        if (!route::isSend(b) && route::cellOn(s, SrcProg, b))   // the program already plays on the user's own device
            o.hint = K("잡은 소리를 듣기(A) 쪽으로도 켜면 두 번 들릴 수 있어요");
        if (o.note.isEmpty() && o.speakerVoice) {
            o.note = K("스피커로 내 목소리가 나가면 마이크로 되돌아와 울릴 수 있습니다");
            o.problem = true;
        }
    }
    return out;
}

void Controller::openDevices()
{
    if (io && openAudio) io->open(s);
    duckTicks = 10;   // the sessions exist once the streams run: opt them out of ducking shortly after
    sendChangeMessage();
}

// Windows lowers "other" sounds while a call (communications stream) is active. Our send output and
// monitor must keep their level, so this process's sessions on those devices opt out. Other programs'
// sessions are never touched. Called after every device (re)open; failing only logs.
void Controller::applyDuckingOptOut()
{
    if (!openAudio) return;
    juce::StringArray names;   // every bus device (B1 first, as before), once each
    for (int b : { (int) BusB1, (int) BusA1, (int) BusA2 }) {
        const auto n = route::busDevice(s, b);
        if (n.isNotEmpty() && !names.contains(n)) names.add(n);
    }
    juce::String log;
    duckingOptOuts = win::excludeOwnSessionsFromDucking(names, log);
    duckingLog = log;
    DBG("ducking opt-out: " << log);
}

DeviceStatus Controller::deviceStatus() const
{
    return io ? io->status() : DeviceStatus();
}

bool Controller::cableInstalled() const
{
    return io != nullptr && io->findCableInput().isNotEmpty();
}

bool Controller::devicesMissing() const
{
    if (io == nullptr) return false;
    const auto ins = io->inputNames(s.deviceType);
    const auto outs = io->outputNames(s.deviceType);
    return s.inputName.isEmpty() || !ins.contains(s.inputName) || s.outputName.isEmpty() || !outs.contains(s.outputName);
}

juce::StringArray Controller::inputNames() const { return io ? io->inputNames() : juce::StringArray(); }
juce::StringArray Controller::outputNames() const { return io ? io->outputNames() : juce::StringArray(); }

// ------------------------------------------------------------------ latency
juce::String Controller::startLatencyMeasure()
{
    if (!io || !openAudio) return K("소리 장치가 꺼져 있습니다");
    if (latencyTicks >= 0) return K("측정 중입니다");
    const auto st = io->status();
    if (!st.mainOpen || !st.hasOutput) return K("보내는 출력이 열려 있지 않습니다");

    auto cap = s.captureName.isNotEmpty() ? s.captureName : io->findCableOutput();
    if (cap.isEmpty()) return K("가상 케이블이 없습니다");
    // the click must only ever go into a virtual loop (never speakers or headphones)
    if (!AudioIO::isLoopbackPair(s.outputName, cap)) return K("보내는 출력을 CABLE Input 으로 골라 주세요");

    const auto err = io->startLatencyCapture(cap);
    if (err.isNotEmpty()) return err;
    eng.probe().start(5, 0.35);
    latencyTicks = 0;
    latencyMessage = {};
    sendChangeMessage();
    return {};
}

void Controller::finishLatency()
{
    latencyTicks = -1;
    if (io) io->stopLatencyCapture();
    const double ms = eng.probe().medianMs();
    if (ms >= 0) {
        s.measuredLoopMs = ms;
        latencyMessage = {};
        settingsChanged(false);
    } else {
        eng.probe().cancel();
        latencyMessage = K("클릭이 돌아오지 않았습니다");
        sendChangeMessage();
    }
}

LatencyInfo Controller::latency() const
{
    LatencyInfo li;
    li.running = latencyTicks >= 0;
    li.message = latencyMessage;
    const auto st = deviceStatus();
    const double sr = st.sampleRate > 0 ? st.sampleRate : eng.sampleRate();
    li.inputMs = 1000.0 * st.inputLatency / sr;
    li.processMs = 1000.0 * eng.voiceLatencySamples() / sr;   // the voice path now: talk 0 (or the voice changer), sing

    const auto cap = s.captureName.isNotEmpty() ? s.captureName : (io ? io->findCableOutput() : juce::String());
    if (s.measuredLoopMs >= 0 && AudioIO::isLoopbackPair(s.outputName, cap)) {
        li.measured = true;
        li.loopMs = s.measuredLoopMs;
        li.totalMs = li.loopMs + li.inputMs + li.processMs;
    } else {
        // estimate: device-reported latencies + processing
        li.totalMs = li.inputMs + li.processMs + 1000.0 * (st.outputLatency + st.bufferSize) / sr;
    }
    return li;
}

// ------------------------------------------------------------------ recording
juce::File Controller::recordFolder() const
{
    return s.recordFolder.isNotEmpty() ? juce::File(s.recordFolder) : Recorder::defaultFolder();
}

juce::String Controller::startRecording()
{
    if (rec.isRecording()) return {};
    recLostNote = false;
    recRefused = {};
    // nothing runs the engine: refuse before any folder or file is made (no empty 0:00 takes)
    if (!openAudio || io == nullptr || !io->status().mainOpen) {
        recRefused = K("소리 장치가 열려 있지 않아 녹음할 수 없어요");
        sendChangeMessage();
        return recRefused;
    }
    juce::String song;
    if (const auto* cs = currentSong()) song = cs->title;
    else if (eng.mr().isLoaded()) song = eng.mr().title();
    const auto err = rec.start(recordFolder(), song, s.recordStems, eng.sampleRate());
    sendChangeMessage();
    return err;
}

void Controller::stopRecording()
{
    if (!rec.isRecording()) return;
    rec.stop();
    sendChangeMessage();
}

RecordStatus Controller::recordStatus() const
{
    RecordStatus r;
    r.recording = rec.isRecording();
    r.seconds = rec.seconds();
    r.folder = rec.folder();
    r.note = rec.note();
    r.problem = rec.noteIsProblem();
    if (recLostNote && !r.recording) {
        r.note = K("장치가 빠져 멈춤") + (r.note.isNotEmpty() ? " · " + r.note : juce::String());
        r.problem = true;
    }
    r.dropEvents = rec.dropEvents();
    if (recRefused.isNotEmpty() && !r.recording) {
        r.note = recRefused;
        r.problem = true;
        r.folder = {};
    }
    return r;
}

void Controller::timerCallback()
{
    if (saveCountdown > 0 && --saveCountdown == 0) saveNow();
    if (rec.service()) sendChangeMessage();   // disk full, length limit, device restarted
    followHeardKey();   // the moved sound came out: auto-tune/harmony key with it
    {   // 키 조절 finished / refused: the windows show it
        const bool busy = keyShiftBusy(), refused = keyShiftRefused();
        if (busy != lastKeyBusy || refused != lastKeyRefused) {
            lastKeyBusy = busy;
            lastKeyRefused = refused;
            sendChangeMessage();
        }
    }
    if (duckTicks >= 0 && --duckTicks < 0) applyDuckingOptOut();
    if (++loopTicks >= 40) {   // every 2 s (or at once after a new choice)
        loopTicks = 0;
        serviceLoop();
    }

    if (match.state == ToneMatchStatus::State::Listening) serviceToneMatch();

    if (latencyTicks >= 0) {
        ++latencyTicks;
        if (!eng.probe().isRunning() || latencyTicks > 20 * 6) finishLatency();
    }
}

// ---------------------------------------------------------------- 목소리 톤
void Controller::setToneTilt(float tilt)
{
    tilt = std::isfinite(tilt) ? juce::jlimit(-10.0f, 10.0f, tilt) : 0.0f;
    if (std::abs(tilt) < 1.0e-3f) tilt = 0.0f;   // the middle is the middle (a slider's 0.1 steps add up)
    s.toneTilt = tilt;   // the bands' own gains stay; the handle is added when applied (ToneTilt.h)
    settingsChanged();
}

singdsp::ToneParams Controller::appliedTone() const { return effectiveTone(s.tone, s.toneTilt); }

void Controller::resetTone()
{
    s.tone = singdsp::ToneParams();
    s.toneTilt = 0.0f;
    if (match.state != ToneMatchStatus::State::Listening) match = {};
    settingsChanged();
}

juce::String Controller::startToneMatch()
{
    const auto st = deviceStatus();
    if (!openAudio || !st.mainOpen || !st.hasInput || st.sampleRate <= 0.0) {
        match = {};
        match.state = ToneMatchStatus::State::Failed;
        match.note = juce::String::fromUTF8("마이크가 꺼져 있어요");
        sendChangeMessage();
        return match.note;
    }
    match = {};
    match.state = ToneMatchStatus::State::Listening;
    match.note = juce::String::fromUTF8("평소처럼 10초 말해 보세요");
    matcher.prepare(st.sampleRate);
    matcher.setGateDb(s.gateThresholdDb);
    matchBuf.assign(4096, 0.0f);
    auto& tap = eng.micTap();
    tap.drain();
    tap.dropped.store(0);
    tap.wanted.store(true);
    sendChangeMessage();
    return {};
}

void Controller::cancelToneMatch()
{
    eng.micTap().wanted.store(false);
    eng.micTap().drain();
    match = {};
    sendChangeMessage();
}

void Controller::serviceToneMatch()
{
    auto& tap = eng.micTap();
    float* d[1] = { matchBuf.data() };
    for (int got; (got = tap.pull(d, (int) matchBuf.size())) > 0;) matcher.push(matchBuf.data(), got);
    match.progress = (float) juce::jlimit(0.0, 1.0, matcher.secondsHeard() / toneMatchSeconds);
    const auto st = deviceStatus();
    const bool lost = !st.mainOpen || !st.hasInput;
    if (!lost && matcher.secondsHeard() < toneMatchSeconds) {
        sendChangeMessage();
        return;
    }
    tap.wanted.store(false);
    tap.drain();
    if (lost) {
        match = {};
        match.state = ToneMatchStatus::State::Failed;
        match.note = juce::String::fromUTF8("마이크가 꺼져 있어요");
        sendChangeMessage();
        return;
    }
    const auto r = matcher.result(s.tone);
    matcher.reset();   // nothing of the voice is kept past this point
    if (r.status != singdsp::ToneMatchResult::Status::Ok) {
        match = {};
        match.state = ToneMatchStatus::State::Failed;
        match.note = juce::String::fromUTF8(r.status == singdsp::ToneMatchResult::Status::TooNoisy
                                                ? "주변 소리가 커요. 조용한 곳에서 다시 해 보세요"
                                                : "목소리가 잘 안 들려요. 마이크 가까이에서 다시 해 보세요");
        sendChangeMessage();
        return;
    }
    match.state = ToneMatchStatus::State::Done;
    match.progress = 1.0f;
    match.hasResult = true;
    match.result = r;
    match.before = s.tone;
    match.beforeTilt = s.toneTilt;
    match.note = juce::String::fromUTF8("맞췄어요. 자세히에서 더 고칠 수 있어요");
    for (int b = 1; b < singdsp::ToneParams::kBands; ++b) {
        auto& band = s.tone.bands[(size_t) b];
        band.on = true;
        band.gainDb = r.gainDb[(size_t) b];
    }
    s.tone.bypass = false;
    s.toneTilt = 0.0f;
    settingsChanged();
}

void Controller::undoToneMatch()
{
    if (!match.hasResult) return;
    s.tone = match.before;
    s.toneTilt = match.beforeTilt;
    match = {};
    settingsChanged();
}

}  // namespace sm
