// LoopTest.cpp - real test of the program loop-back (process capture) without any speaker:
//   SingModeLoopTest.exe                 run the test (30 s)
//   SingModeLoopTest.exe --play <hz> <s>  child: play a -20 dBFS sine on "CABLE In 16ch" only
// Two child processes play 440 Hz and 1000 Hz on the virtual cable "CABLE In 16ch" (never
// speakers, headphones, Sonar or "CABLE Input", which may be wired to Discord). The app's
// ProcessLoopback captures the 440 Hz child only and feeds SingEngine in real time; the send
// output must contain 440 Hz and not 1000 Hz. Refuses to play when anything listens on
// "CABLE Output" (CABLE In 16ch feeds it too).
#include "core/SingEngine.h"
#include "platform/ProcessLoopback.h"
#include "platform/Win32Util.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <cstdio>

using namespace sm;

static constexpr double kPi = 3.14159265358979323846;

static void out(const juce::String& s)
{
    std::fputs(s.toRawUTF8(), stdout);
    std::fflush(stdout);
}

static std::unique_ptr<juce::AudioIODeviceType> wasapiShared()
{
    std::unique_ptr<juce::AudioIODeviceType> t(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
    if (t) t->scanForDevices();
    return t;
}

// the 16-channel input of VB-Cable, and nothing else
static juce::String find16ch(const juce::StringArray& outs)
{
    for (auto& n : outs)
        if (n.startsWithIgnoreCase("CABLE In 16ch")) return n;
    return {};
}

static juce::String findCableOutput(const juce::StringArray& ins)
{
    for (auto& n : ins)
        if (n.startsWithIgnoreCase("CABLE Output")) return n;
    return {};
}

// ------------------------------------------------------------------ child: play a sine
struct Sine : juce::AudioIODeviceCallback {
    double hz = 440.0, rate = 48000.0, phase = 0.0;
    void audioDeviceAboutToStart(juce::AudioIODevice* d) override { rate = d->getCurrentSampleRate(); }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* o, int numOut, int n,
                                          const juce::AudioIODeviceCallbackContext&) override
    {
        for (int i = 0; i < n; ++i) {
            const float v = 0.1f * (float) std::sin(phase);   // -20 dBFS peak
            phase += 2.0 * kPi * hz / rate;
            if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
            for (int c = 0; c < numOut; ++c) if (o[c] != nullptr) o[c][i] = c < 2 ? v : 0.0f;
        }
    }
};

static int play(double hz, double seconds)
{
    auto t = wasapiShared();
    if (!t) return 10;
    const auto name = find16ch(t->getDeviceNames(false));
    if (name.isEmpty()) { out("REFUSED: CABLE In 16ch not found\n"); return 11; }
    std::unique_ptr<juce::AudioIODevice> d(t->createDevice(name, {}));
    if (!d) return 12;
    juce::BigInteger outs;
    outs.setRange(0, 2, true);
    const auto rates = d->getAvailableSampleRates();
    const double rate = rates.contains(48000.0) ? 48000.0 : (rates.isEmpty() ? 0.0 : rates[0]);
    const auto err = d->open({}, outs, rate, d->getDefaultBufferSize());
    if (err.isNotEmpty()) { out("open failed: " + err + "\n"); return 13; }
    Sine s;
    s.hz = hz;
    d->start(&s);
    juce::Thread::sleep((int) (seconds * 1000.0));
    d->stop();
    d->close();
    return 0;
}

// ------------------------------------------------------------------ parent
struct Child {
    PROCESS_INFORMATION pi {};
    bool ok = false;
    bool start(const juce::String& exe, double hz, double sec)
    {
        STARTUPINFOW si {};
        si.cb = sizeof(si);
        juce::String cmd = "\"" + exe + "\" --play " + juce::String(hz) + " " + juce::String(sec);
        std::wstring w(cmd.toWideCharPointer());
        ok = CreateProcessW(nullptr, w.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != 0;
        return ok;
    }
    void end()
    {
        if (!ok) return;
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 0);   // our own child
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        ok = false;
    }
};

static double goertzelRms(const float* x, int n, double hz, double rate)
{
    const double w = 2.0 * kPi * hz / rate, c = 2.0 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (int i = 0; i < n; ++i) {
        const double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double power = s1 * s1 + s2 * s2 - c * s1 * s2;
    return std::sqrt(2.0 * power) / n;   // |X| = A*N/2 -> RMS = A/sqrt2 = sqrt(2)*|X|/N
}

static double db(double v) { return v > 1.0e-12 ? 20.0 * std::log10(v) : -240.0; }

// capture `pid` into the engine for `seconds`, driving processBlock in real time
struct RunResult {
    double rms440 = 0, rms1000 = 0;
    int gaps = 0, underflows = 0, discontinuities = 0, packets = 0;
    juce::int64 frames = 0;
    win::ProcessLoopback::State endState = win::ProcessLoopback::State::Off;
    juce::String error;
};

static RunResult capture(juce::uint32 pid, double seconds)
{
    RunResult r;
    const double rate = 48000.0;
    const int block = 480;
    SingEngine eng(false);
    AppSettings s;
    s.reverb = 0.0f;
    s.loopVolume = 1.0f;
    eng.applySettings(s);
    eng.prepare(rate, block);
    eng.setMode(Mode::Sing);
    eng.setLoopDelayMs(45.0);
    eng.setLoopActive(true);

    win::ProcessLoopback cap;
    cap.start(pid, [&eng](const float* l, const float* rr, int n) { eng.loopFifo().push(l, rr, n); });

    const int total = (int) (seconds * rate);
    std::vector<float> sendL((size_t) total, 0.0f), sendR((size_t) block);
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    int done = 0;
    while (done < total) {
        const double due = (double) (done + block) / rate * 1000.0;
        const double now = juce::Time::getMillisecondCounterHiRes() - t0;
        if (now < due) { juce::Thread::sleep(juce::jmax(1, (int) (due - now) - 1)); continue; }
        const int n = juce::jmin(block, total - done);
        eng.processBlock(nullptr, sendL.data() + done, sendR.data(), n, done / rate);   // no microphone
        done += n;
    }
    r.endState = cap.state();
    r.error = cap.error();
    r.frames = cap.framesCaptured();
    r.discontinuities = cap.discontinuities();
    r.packets = cap.packets();
    r.underflows = eng.loopFifo().underflowCount();
    cap.stop();

    // skip the first 2 s (activation, FIFO priming, gain ramps)
    const int from = (int) (2.0 * rate);
    const int len = total - from;
    if (len > 0) {
        r.rms440 = goertzelRms(sendL.data() + from, len, 440.0, rate);
        r.rms1000 = goertzelRms(sendL.data() + from, len, 1000.0, rate);
        // gaps: 10 ms windows whose level falls 20 dB under the steady 440 Hz level
        const double expectRms = r.rms440;
        int run = 0;
        for (int p = from; p + block <= total; p += block) {
            double e = 0;
            for (int i = 0; i < block; ++i) e += (double) sendL[(size_t) (p + i)] * sendL[(size_t) (p + i)];
            const bool low = std::sqrt(e / block) < expectRms * 0.1;
            if (low && run == 0) ++r.gaps;
            run = low ? run + 1 : 0;
        }
    }
    return r;
}

static const char* stateName(win::ProcessLoopback::State s)
{
    using St = win::ProcessLoopback::State;
    switch (s) {
        case St::Off: return "off";
        case St::Starting: return "starting";
        case St::Running: return "running";
        case St::Ended: return "ended";
        case St::Failed: return "failed";
    }
    return "?";
}

static int runTest()
{
    auto t = wasapiShared();
    if (!t) { out("REFUSED: WASAPI not available\n"); return 2; }
    const auto play16 = find16ch(t->getDeviceNames(false));
    const auto cableOut = findCableOutput(t->getDeviceNames(true));
    out("render device: " + (play16.isEmpty() ? juce::String("(none)") : play16) + "\n");
    if (play16.isEmpty()) { out("REFUSED: CABLE In 16ch not found\n"); return 2; }
    if (cableOut.isNotEmpty()) {
        const auto listeners = win::activeSessionsOnEndpoint(cableOut, true);
        if (!listeners.isEmpty()) {
            out("REFUSED: programs are listening on " + cableOut + ": " + listeners.joinIntoString(", ") + " (no test tone sent)\n");
            return 3;
        }
        out("nobody listens on " + cableOut + "\n");
    }

    // Windows ducking: read only (the setting, and who has a communications stream right now)
    {
        const int pref = win::userDuckingPreference();
        const auto comm = win::communicationSessions();
        out("ducking preference=" + juce::String(pref) + " (0 mute, 1 -80%, 2 -50%, 3 nothing; missing = 1)\n");
        out("active sessions on the default communications devices: " + (comm.isEmpty() ? juce::String("none") : comm.joinIntoString(", ")) + "\n");
    }

    // our own playback session opts out of ducking: open the virtual device with silence, opt out, report
    int fails = 0;
    {
        Sine quiet;
        quiet.hz = 0.0;   // phase stays 0 -> exact silence
        std::unique_ptr<juce::AudioIODevice> d(t->createDevice(play16, {}));
        juce::BigInteger outs;
        outs.setRange(0, 2, true);
        const bool opened = d != nullptr && d->open({}, outs, 48000.0, d->getDefaultBufferSize()).isEmpty();
        if (opened) d->start(&quiet);
        juce::Thread::sleep(300);
        juce::String log;
        const int n = win::excludeOwnSessionsFromDucking({ play16 }, log);
        out("ducking opt-out of our own session (silent stream on " + play16 + "): accepted=" + juce::String(n) + "\n  " + log.trim() + "\n");
        const bool ok = opened && n >= 1;
        out(juce::String("  RESULT ducking-opt-out=") + (ok ? "PASS" : "FAIL") + "\n");
        fails += ok ? 0 : 1;
        if (opened) { d->stop(); d->close(); }
    }

    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    Child a, b;
    const double playSec = 45.0;
    if (!a.start(exe, 440.0, playSec) || !b.start(exe, 1000.0, playSec)) {
        out("cannot start the tone players\n");
        a.end();
        b.end();
        return 4;
    }
    out("players: 440 Hz pid " + juce::String((int) a.pi.dwProcessId) + ", 1000 Hz pid " + juce::String((int) b.pi.dwProcessId) + "\n");
    juce::Thread::sleep(1500);

    const auto r = capture(a.pi.dwProcessId, 30.0);
    {
        const auto comm = win::communicationSessions();
        out("communications sessions right after the capture: " + (comm.isEmpty() ? juce::String("none") : comm.joinIntoString(", ")) + "\n");
    }
    const double sep = db(r.rms440) - db(r.rms1000);
    out("capture 440 Hz player for 30 s: state=" + juce::String(stateName(r.endState)) + " packets=" + juce::String(r.packets)
        + " frames=" + juce::String(r.frames) + " (" + juce::String(r.frames / 48000.0, 2) + " s)\n");
    out("  send output: 440 Hz " + juce::String(db(r.rms440), 1) + " dBFS rms (played -23.0), 1000 Hz " + juce::String(db(r.rms1000), 1)
        + " dBFS -> separation " + juce::String(sep, 1) + " dB\n");
    out("  gaps (10 ms windows 20 dB low)=" + juce::String(r.gaps) + " fifo underflows=" + juce::String(r.underflows)
        + " WASAPI discontinuities=" + juce::String(r.discontinuities) + (r.error.isNotEmpty() ? " error='" + r.error + "'" : juce::String()) + "\n");
    const bool okA = r.endState == win::ProcessLoopback::State::Running && std::abs(db(r.rms440) + 23.0) < 2.0 && sep > 60.0 && r.gaps == 0;
    out(juce::String("  RESULT only-that-program=") + (okA ? "PASS" : "FAIL") + "\n");
    fails += okA ? 0 : 1;

    // the other way round, shorter: the 1000 Hz player only
    const auto r2 = capture(b.pi.dwProcessId, 6.0);
    const double sep2 = db(r2.rms1000) - db(r2.rms440);
    out("capture 1000 Hz player for 6 s: 1000 Hz " + juce::String(db(r2.rms1000), 1) + " dBFS, 440 Hz " + juce::String(db(r2.rms440), 1)
        + " dBFS -> separation " + juce::String(sep2, 1) + " dB\n");
    const bool okB = sep2 > 60.0;
    out(juce::String("  RESULT reverse=") + (okB ? "PASS" : "FAIL") + "\n");
    fails += okB ? 0 : 1;

    // the program goes away while captured: no crash, state "ended"
    {
        win::ProcessLoopback cap;
        std::atomic<int> got { 0 };
        cap.start(a.pi.dwProcessId, [&got](const float*, const float*, int n) { got.fetch_add(n); });
        juce::Thread::sleep(1000);
        a.end();
        juce::Thread::sleep(1500);
        const auto st = cap.state();
        out("player closed while captured: state=" + juce::String(stateName(st)) + " frames before=" + juce::String(got.load()) + "\n");
        const bool okC = st == win::ProcessLoopback::State::Ended && got.load() > 0;
        out(juce::String("  RESULT program-closed=") + (okC ? "PASS" : "FAIL") + "\n");
        fails += okC ? 0 : 1;
        cap.stop();
    }
    b.end();
    out(fails == 0 ? "ALL PASS\n" : "FAILED\n");
    return fails == 0 ? 0 : 1;
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (argc >= 4 && juce::String(argv[1]) == "--play")
        return play(juce::String(argv[2]).getDoubleValue(), juce::String(argv[3]).getDoubleValue());
    return runTest();
}
