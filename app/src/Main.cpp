// Main.cpp - 방구석오인페 (SingMode) application shell: windows, tray, hotkeys, command-line modes.
//   SingMode.exe                      normal run (tray, F9/F10)
//   SingMode.exe --no-audio           UI only, no device is opened, no hotkeys/tray
//   SingMode.exe --snapshot <dir> [--view simple|advanced]
//                                     render the windows to PNG files and exit (nothing shown); --view: the
//                                     심플 / 고급 screen of the regular pictures (default 심플); the mode_* pictures
//                                     and ui_counts.txt always show both
//   SingMode.exe --list-devices       print device names (UTF-8) and exit
//   SingMode.exe --selftest <in.wav> <out.wav> [--mode sing|talk] [--mr <mr.wav>] [--reverb n] [--retune ms] [--transpose n]
//                                     [--voice preset] [--voice-pitch n] [--voice-throat x]   (more in OfflineRunner.cpp)
//   SingMode.exe --devicetest list|loop|engine|missing|settings|latency|shell ...   (see core/DeviceTest.h)
#include "core/Controller.h"
#include "core/DeviceTest.h"
#include "core/OfflineRunner.h"
#include "core/ToneTilt.h"
#include "core/VoicePresets.h"
#include "platform/Hotkeys.h"
#include "platform/Win32Util.h"
#include "ui/AppWindows.h"

namespace sm {

static bool isCliMode(const juce::StringArray& a)
{
    return a.contains("--list-devices") || a.contains("--selftest") || a.contains("--snapshot") || a.contains("--no-audio")
        || a.contains("--devicetest");
}

struct Poller : juce::Timer {
    std::function<void()> fn;
    void timerCallback() override { if (fn) fn(); }
};

static bool saveSnapshot(juce::Component& c, const juce::File& f)
{
    const auto img = c.createComponentSnapshot(c.getLocalBounds(), true, 1.0f);
    f.deleteFile();
    juce::FileOutputStream os(f);
    juce::PNGImageFormat png;
    return os.openedOk() && png.writeImageToStream(img, os);
}

class SingModeApp : public juce::JUCEApplication, private juce::ChangeListener {
public:
    const juce::String getApplicationName() override { return "SingMode"; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override { return isCliMode(getCommandLineParameterArray()); }

    void anotherInstanceStarted(const juce::String&) override { openMain(); }

    void initialise(const juce::String&) override
    {
        const auto args = getCommandLineParameterArray();
        // tests: keep the user's own settings.json / songs.json out of it
        const bool dataDir = args.contains("--data-dir") && args.indexOf("--data-dir") + 1 < args.size();
        if (dataDir)
            AppSettings::setDataDirForTest(juce::File::getCurrentWorkingDirectory().getChildFile(argValue(args, "--data-dir").unquoted()));

        if (args.contains("--list-devices")) {
            win::writeStdout(listDevicesText());
            finish(0);
            return;
        }
        if (args.contains("--selftest")) {
            juce::String text;
            const int rc = runSelftest(args, text);
            win::writeStdout(text);
            finish(rc);
            return;
        }
        if (args.contains("--devicetest")) {
            const auto what = argValue(args, "--devicetest");
            if (what == "latency") { startLatencyTest(args); return; }
            if (what == "shell") { juce::LookAndFeel::setDefaultLookAndFeel(&lnf); startShellTest(args); return; }
            juce::String text;
            const int rc = runDeviceTest(args, text);
            win::writeStdout(text);
            finish(rc);
            return;
        }

        juce::LookAndFeel::setDefaultLookAndFeel(&lnf);

        if (args.contains("--snapshot")) {
            const int i = args.indexOf("--snapshot");
            const juce::File dir = i + 1 < args.size() ? juce::File::getCurrentWorkingDirectory().getChildFile(args[i + 1].unquoted())
                                                       : juce::File::getCurrentWorkingDirectory();
            snapAdvanced = argValue(args, "--view", "simple") == "advanced";
            finish(snapshots(dir));
            return;
        }

        const bool noAudio = args.contains("--no-audio");
        // --no-audio touches no file, unless --data-dir gives it a test folder of its own
        const bool useFiles = !noAudio || dataDir;
        controller = std::make_unique<Controller>(!noAudio, useFiles ? AppSettings::defaultFile() : juce::File(),
                                                  useFiles ? SongLibrary::defaultFile() : juce::File());
        controller->addChangeListener(this);

        buildWindows();

        if (!noAudio) {
            controller->openDevices();
            startShell();
        }

        openMain();
        // first run, or the saved microphone / send output is gone: walk through setup again
        if (!controller->settings().firstRunDone || (!noAudio && controller->devicesMissing())) openSetup();
        // F9/F10 taken by another program: say so and let the user pick other keys
        if (controller->hotkeyProblem.isNotEmpty()) openSettings();
    }

    // hotkeys + tray (normal run and --devicetest shell)
    void startShell()
    {
        hotkeys = std::make_unique<Hotkeys>();
        hotkeys->onHotkey = [this](int id) {
            if (id == 3) controller->toggleRecording();
            else controller->setMode(id == 1 ? Mode::Sing : Mode::Talk);
        };
        applyHotkeys();

        tray = std::make_unique<ui::TrayIcon>();
        tray->onOpen = [this] { openMain(); };
        tray->onSing = [this] { controller->setMode(Mode::Sing); };
        tray->onTalk = [this] { controller->setMode(Mode::Talk); };
        tray->onRecord = [this] { controller->toggleRecording(); };
        tray->onQuit = [this] { quit(); };
        tray->setMode(controller->mode() == Mode::Sing);
        tray->setRecording(controller->isRecording());
    }

    // ---------------------------------------------------------------- --devicetest latency
    // The app's own latency button path (Controller::startLatencyMeasure) on real devices.
    void startLatencyTest(const juce::StringArray& args)
    {
        controller = std::make_unique<Controller>(true, juce::File());  // no settings file is touched
        auto& s = controller->settings();
        // defaults: the microphone the app itself picks (Windows default, not virtual), a virtual
        // output, and the capture that hears that output; --mic / --out / --capture override
        const auto ins = controller->inputNames(), outs = controller->outputNames();
        const auto micArg = argValue(args, "--mic", {});
        s.inputName = micArg.isNotEmpty() ? findDeviceName(ins, micArg) : s.inputName;
        const auto outArg = argValue(args, "--out", {});
        s.outputName = outArg.isNotEmpty() ? findDeviceName(outs, outArg) : AudioIO::chooseTestOutput(outs);
        const auto capArg = argValue(args, "--capture", {});
        s.captureName = capArg.isNotEmpty() ? findDeviceName(ins, capArg) : AudioIO::findLoopCapture(ins, s.outputName);
        s.monitorName = {};
        route::setBusDevice(s, BusA2, {});   // no real headphones / speakers in a test (A1 and A2 off)
        s.measuredLoopMs = -1.0;
        s.bufferSize = argValue(args, "--buffer", juce::String(s.bufferSize)).getIntValue();
        // --mode sing|talk (default talk), --tone-on: a strong 목소리 톤 (handle at 하이 + low cut) to show it adds no delay
        if (argValue(args, "--mode", "talk") == "sing") controller->setMode(Mode::Sing);
        if (args.contains("--tone-on")) {
            s.toneTilt = 10.0f;
            s.tone.bands[0].on = true;
        }
        report << "mode=" << (controller->mode() == Mode::Sing ? "sing" : "talk") << " tone=" << (s.tone.isNeutral() ? "neutral" : "on") << "\n";
        report << "mic=" << s.inputName << "\nout=" << s.outputName << "\ncapture=" << s.captureName << "\n";
        if (!isSafeTestOutput(s.outputName) || s.captureName.isEmpty()) {
            report << "REFUSED: output must be a virtual device (CABLE Input / Steam) and its loop capture must exist\n";
            endTest(2);
            return;
        }
        const auto listeners = win::activeSessionsOnEndpoint(s.captureName, true);
        if (!listeners.isEmpty()) {
            report << "REFUSED: another program is listening: " << listeners.joinIntoString(", ") << "\n";
            endTest(3);
            return;
        }
        controller->settingsChanged(true);  // opens the devices (no file -> nothing saved)

        poller = std::make_unique<Poller>();
        pollTicks = 0;
        poller->fn = [this] {
            ++pollTicks;
            if (pollTicks == 5) {  // 0.5 s after opening
                const auto st = controller->deviceStatus();
                report << "device: open=" << (int) st.mainOpen << " rate=" << st.sampleRate << " buffer=" << st.bufferSize
                       << " inLatency=" << st.inputLatency << " outLatency=" << st.outputLatency << " error='" << st.mainError << "'\n";
                const auto err = controller->startLatencyMeasure();
                report << "startLatencyMeasure: " << (err.isEmpty() ? juce::String("started") : err) << "\n";
                if (err.isNotEmpty()) endTest(1);
                return;
            }
            if (pollTicks > 5 && !controller->latency().running) {
                const auto li = controller->latency();
                auto& p = controller->engine().probe();
                report << "clicks=" << p.resultCount() << " misses=" << p.missCount() << " values:";
                for (int i = 0; i < p.resultCount(); ++i) report << " " << juce::String(p.result(i), 2);
                report << "\nmeasured=" << (int) li.measured << " loopMs=" << juce::String(li.loopMs, 2) << " inputMs="
                       << juce::String(li.inputMs, 2) << " processMs=" << juce::String(li.processMs, 2) << " totalMs="
                       << juce::String(li.totalMs, 2) << " message='" << li.message << "'\n";
                // the app's own ducking opt-out (Controller timer after the device opened)
                report << "ducking opt-out (Controller): accepted=" << controller->duckingOptOutCount() << "\n"
                       << controller->duckingOptOutLog();
                endTest(li.measured ? 0 : 1);
            }
            if (pollTicks > 200) { report << "timeout\n"; endTest(1); }
        };
        poller->startTimer(100);
    }

    // ---------------------------------------------------------------- --devicetest shell
    // Hotkeys, tray and window close on the real shell, without pressing keys or taking focus.
    void startShellTest(const juce::StringArray& args)
    {
        testMode = true;
        ui::AppWindow::testWorkAreaHeight = argValue(args, "--work-height", "0").getIntValue();
        const juce::File dir(argValue(args, "--dir", juce::File::getSpecialLocation(juce::File::tempDirectory).getFullPathName()));
        const auto file = dir.getChildFile("shell_settings.json");
        {
            AppSettings s;
            s.firstRunDone = true;
            s.advancedView = true;   // the loop rows below are a 고급 part of the main window
            s.saveTo(file);
        }
        controller = std::make_unique<Controller>(false, file);  // never opens a sound device
        controller->addChangeListener(this);
        buildWindows();

        if (args.contains("--hold-f9")) {  // stand-in for another program that already owns F9
            blocker = std::make_unique<Hotkeys>();
            const auto e = blocker->setKeys({ 0x78, 0 }, { 0x87, 0 });  // F9, F24
            report << "blocker holds F9: " << (int) blocker->registered(1) << (e.isNotEmpty() ? " (" + e + ")" : juce::String()) << "\n";
        }

        startShell();  // the same code the normal run uses
        report << "RegisterHotKey sing(" << hotkeyToText(controller->settings().singKey) << ")=" << (int) hotkeys->registered(1)
               << " talk(" << hotkeyToText(controller->settings().talkKey) << ")=" << (int) hotkeys->registered(2)
               << " problem='" << controller->hotkeyProblem << "'\n";
        if (controller->hotkeyProblem.isNotEmpty()) openSettings();  // same reaction as the normal run
        report << "settings window shown for the problem=" << (int) (settingsWin != nullptr && settingsWin->isVisible()) << "\n";

        int fails = 0;
        // WM_HOTKEY straight to our own message window (no key is pressed)
        win::sendHotkeyMessage(hotkeys->windowHandle(), 1);
        const bool singOk = controller->mode() == Mode::Sing;
        win::sendHotkeyMessage(hotkeys->windowHandle(), 2);
        const bool talkOk = controller->mode() == Mode::Talk;
        report << "WM_HOTKEY 1 -> sing=" << (int) singOk << ", WM_HOTKEY 2 -> talk=" << (int) talkOk << "\n";
        fails += singOk && talkOk ? 0 : 1;

        hotkeys.reset();   // release F9/F10 right away
        blocker.reset();

        poller = std::make_unique<Poller>();
        pollTicks = 0;
        poller->fn = [this] {
            ++pollTicks;
            if (pollTicks == 3) {
                const bool trayOk = tray != nullptr && win::trayIconRegistered(tray->getWindowHandle());
                report << "tray icon registered (Shell_NotifyIconGetRect)=" << (int) trayOk << "\n";
                shellFails += trayOk ? 0 : 1;

                openMain();  // off-screen, no focus
                const bool shown = mainWin->isVisible();
                mainWin->closeButtonPressed();
                const bool hidden = !mainWin->isVisible();
                report << "main window shown=" << (int) shown << " -> close -> hidden=" << (int) hidden
                       << " app keeps running (no quit)=" << (int) !quitRequested << " tray still there="
                       << (int) (tray != nullptr && win::trayIconRegistered(tray->getWindowHandle())) << "\n";
                shellFails += shown && hidden && !quitRequested ? 0 : 1;
                if (settingsWin) settingsWin->setVisible(false);

                // "other program's sound" opened: the window must stay inside the work area (the view scrolls)
                if (auto* mv = dynamic_cast<ui::MainView*>(mainWin->view())) {
                    mv->setLoopOpen(true);
                    const auto area = ui::AppWindow::workAreaFor(mainWin->getScreenBounds());
                    const bool fits = mainWin->getHeight() <= area.getHeight();
                    report << "loop rows open: view " << mv->getWidth() << "x" << mv->getHeight() << " window " << mainWin->getWidth()
                           << "x" << mainWin->getHeight() << " work area h=" << area.getHeight() << " fits=" << (int) fits << "\n";
                    shellFails += fits && mv->getHeight() == mv->preferredSize().y ? 0 : 1;
                    controller->setDuckingPreferenceForTest(3);   // injected, the registry is only read
                }
            }
            // ducking note: "do nothing" (3) hides the line, anything else shows it (rows open: 4 vs 5)
            if (pollTicks == 4 || pollTicks == 5) {
                if (auto* mv = dynamic_cast<ui::MainView*>(mainWin->view())) {
                    const int want = ui::MainView::kBaseHeight + (pollTicks == 4 ? 4 : 5) * 40;
                    report << "ducking pref " << (pollTicks == 4 ? 3 : 1) << " -> main view height " << mv->getHeight() << " (want " << want << ")\n";
                    shellFails += mv->getHeight() == want ? 0 : 1;
                    if (pollTicks == 4) controller->setDuckingPreferenceForTest(1);
                    else {
                        controller->setDuckingPreferenceForTest(-1);
                        mv->setLoopOpen(false);
                    }
                }
            }
            if (pollTicks == 6) {
                tray.reset();
                report << (shellFails == 0 ? "RESULT shell=PASS\n" : "RESULT shell=FAIL\n");
                endTest(shellFails == 0 ? 0 : 1);
            }
        };
        shellFails = fails;
        poller->startTimer(100);
    }

    void endTest(int rc)
    {
        if (poller) poller->stopTimer();
        win::writeStdout(report);
        finish(rc);
    }

    void shutdown() override
    {
        if (poller) poller->stopTimer();
        poller.reset();
        if (controller) controller->removeChangeListener(this);
        tray.reset();
        hotkeys.reset();
        blocker.reset();
        routingWin.reset();
        settingsWin.reset();
        setupWin.reset();
        tuneWin.reset();
        songsWin.reset();
        harmonyWin.reset();
        voiceAdjWin.reset();
        mainWin.reset();
        controller.reset();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    }

    void systemRequestedQuit() override { quit(); }

private:
    void finish(int rc)
    {
        setApplicationReturnValue(rc);
        quit();
    }

    juce::String applyHotkeys()
    {
        if (!hotkeys) return {};
        const auto& st = controller->settings();
        const auto problem = hotkeys->setKeys(st.singKey, st.talkKey, st.recordKey);
        controller->hotkeyProblem = problem;                      // sing / talk: the settings window opens for it
        controller->recordKeyProblem = hotkeys->recordProblem();  // record key: one line in the main window only
        controller->sendChangeMessage();
        return problem.isNotEmpty() ? problem : hotkeys->recordProblem();   // the settings page shows either
    }

    void buildWindows()
    {
        auto* mv = new ui::MainView(*controller);
        mv->setSize(mv->preferredSize().x, mv->preferredSize().y);
        mv->onOpenTune = [this] { openTune(); };
        mv->onOpenSetup = [this] { openSetup(); };
        mv->onOpenSettings = [this] { openSettings(); };
        mv->onQuit = [this] { quit(); };
        mv->onOpenSongs = [this] { openSongs(); };
        mv->onOpenHarmony = [this] { openHarmony(); };
        mv->onOpenVoiceAdjust = [this] { openVoiceAdjust(); };
        mv->onOpenTone = [this] { openTone(); };
        mv->onSizeChanged = [this, mv] { if (mainWin) mainWin->fitTo(mv->preferredSize()); };
        // closing the main window keeps the app in the tray (quits only without a tray)
        mainWin = std::make_unique<ui::AppWindow>(K("방구석오인페"), mv, [this] {
            if (tray) mainWin->setVisible(false);
            else requestQuit();
        });
    }

    void requestQuit()
    {
        quitRequested = true;
        if (!testMode) quit();
    }

    // test mode: windows go far off-screen and never take focus (SW_SHOWNA)
    void present(ui::AppWindow& w)
    {
        if (!testMode) { w.showAndFocus(); return; }
        w.setTopLeftPosition(-8000, -8000);
        w.setVisible(true);
    }

    void openMain() { if (mainWin) present(*mainWin); }

    void openTune()
    {
        if (!tuneWin) {
            auto* tv = new ui::TuneView(*controller);
            tv->setSize(tv->preferredSize().x, tv->preferredSize().y);
            tuneWin = std::make_unique<ui::AppWindow>(K("오토튠"), tv);
            tv->onSizeChanged = [this, tv] { if (tuneWin) tuneWin->fitTo(tv->preferredSize()); };
        }
        present(*tuneWin);
    }

    void openSongs()
    {
        if (!songsWin) {
            auto* v = new ui::SongsView(*controller);
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            songsWin = std::make_unique<ui::AppWindow>(K("곡 준비"), v);
        }
        present(*songsWin);
    }

    void openHarmony()
    {
        if (!harmonyWin) {
            auto* v = new ui::HarmonyView(*controller);
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            harmonyWin = std::make_unique<ui::AppWindow>(K("화음 설정"), v);
            v->onSizeChanged = [this, v] { if (harmonyWin) harmonyWin->fitTo(v->preferredSize()); };   // 심플 / 고급
        }
        present(*harmonyWin);
    }

    void openVoiceAdjust()
    {
        if (!voiceAdjWin) {
            auto* v = new ui::VoiceAdjustView(*controller);
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            voiceAdjWin = std::make_unique<ui::AppWindow>(K("목소리 조절"), v);
        }
        present(*voiceAdjWin);
    }

    void openTone()
    {
        if (!toneWin) {
            auto* v = new ui::ToneView(*controller);
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            toneWin = std::make_unique<ui::AppWindow>(K("목소리 톤"), v);
            v->onSizeChanged = [this, v] { if (toneWin) toneWin->fitTo(v->preferredSize()); };   // 자세히 opens / folds
        }
        present(*toneWin);
    }

    void openSetup()
    {
        if (!setupWin) {
            auto* sv = new ui::SetupView(*controller);
            sv->setSize(sv->preferredSize().x, sv->preferredSize().y);
            sv->onFinish = [this] { if (setupWin) setupWin->setVisible(false); };
            setupWin = std::make_unique<ui::AppWindow>(K("처음 설정"), sv);
        }
        present(*setupWin);
    }

    void openSettings()
    {
        if (!settingsWin) {
            auto* st = new ui::SettingsView(*controller, [this] { return applyHotkeys(); });
            st->setSize(st->preferredSize().x, st->preferredSize().y);
            st->onOpenRouting = [this] { openRouting(); };
            settingsWin = std::make_unique<ui::AppWindow>(K("설정"), st);
            st->onSizeChanged = [this, st] { if (settingsWin) settingsWin->fitTo(st->preferredSize()); };   // 심플 / 고급
        } else if (auto* st = dynamic_cast<ui::SettingsView*>(settingsWin->view())) {
            st->reload();
        }
        present(*settingsWin);
    }

    void openRouting()
    {
        if (!routingWin) {
            auto* v = new ui::RoutingView(*controller);
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            routingWin = std::make_unique<ui::AppWindow>(K("소리 길 자세히"), v);
        } else if (auto* v = dynamic_cast<ui::RoutingView*>(routingWin->view())) {
            v->reload();
        }
        present(*routingWin);
    }

    void changeListenerCallback(juce::ChangeBroadcaster*) override
    {
        const bool singing = controller->mode() == Mode::Sing;
        if (tray) {
            tray->setMode(singing);
            tray->setRecording(controller->isRecording());
        }
        if (mainWin) mainWin->setIcon(ui::makeAppIcon(singing));
        // 소리 길 자세히 is all 고급 (dB, meters, clocks): switching to 심플 puts it away (its button is hidden too)
        if (!controller->settings().advancedView && routingWin != nullptr && routingWin->isVisible()) routingWin->setVisible(false);
    }

    int snapshots(const juce::File& dir)
    {
        dir.createDirectory();
        Controller ctl(false, juce::File());  // lists device names, opens nothing
        ctl.settings().advancedView = snapAdvanced;
        int failures = 0;
        {
            ui::MainView v(ctl);
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app_main.png")) ? 0 : 1;
        }
        {
            ui::TuneView v(ctl);
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app_tune_simple.png")) ? 0 : 1;
            v.setDetailed(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app_tune_detail.png")) ? 0 : 1;
        }
        {
            ui::SetupView v(ctl);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            v.setStep(1);
            failures += saveSnapshot(v, dir.getChildFile("app_setup.png")) ? 0 : 1;
            v.setDemoNoCable(true);   // a PC without VB-Cable: the link to its download page
            failures += saveSnapshot(v, dir.getChildFile("app_setup_no_cable.png")) ? 0 : 1;
        }
        {
            ui::SettingsView v(ctl, [] { return juce::String(); });
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app_settings.png")) ? 0 : 1;
        }
        failures += snapshotsPhase2(dir);
        return failures == 0 ? 0 : 1;
    }

    // phase 2 windows with demo songs (tiny silent files in a temp folder, one missing on purpose)
    int snapshotsPhase2(const juce::File& dir)
    {
        const auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("singmode_snapshot_songs");
        tmp.createDirectory();
        auto silent = [&tmp](const juce::String& name) {
            const auto f = tmp.getChildFile(name);
            if (!f.existsAsFile()) {
                juce::AudioBuffer<float> b(2, 4800);
                b.clear();
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
                if (auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions {}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(16)))
                    w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
            }
            return f;
        };
        Controller ctl(false, juce::File());
        ctl.settings().advancedView = snapAdvanced;
        auto& lib = ctl.songs();
        auto& a = lib.add(silent(K("노래1_MR.wav")));
        a.title = K("노래 1");
        a.harmonyFile = silent(K("노래1_화음.wav")).getFullPathName();
        a.key = 5;
        auto& b = lib.add(silent(K("연습곡A_MR.wav")));
        b.title = K("연습곡 A (MR만)");
        b.key = 4;
        auto& c = lib.add(silent(K("긴제목_MR.wav")));
        c.title = K("이름이 긴 곡 제목 예시 - 잘림 확인용");
        c.harmonyFile = silent(K("긴제목_화음.wav")).getFullPathName();
        c.key = 9;
        c.scale = singdsp::Scale::Minor;
        auto& d = lib.add(tmp.getChildFile(K("옮겨진 곡_MR.wav")));   // missing on purpose
        d.title = K("옮겨진 곡");
        auto& s = ctl.settings();
        s.currentSongId = lib.songs.front().id;
        s.tune.key = 5;
        s.tune.scale = singdsp::Scale::Major;
        singdsp::applyScale(s.tune);
        s.harmony = true;
        s.loopApp = "chrome.exe";
        s.loopOffsetMs = 5.0f;

        int failures = 0;
        {
            ui::MainView v(ctl);
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app2_main.png")) ? 0 : 1;
            v.setLoopOpen(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app2_main_loop.png")) ? 0 : 1;
        }
        {
            ui::SongsView v(ctl);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app2_songs.png")) ? 0 : 1;
        }
        {
            ui::HarmonyView v(ctl);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app2_harmony.png")) ? 0 : 1;
        }
        {
            s.tune.formant = true;
            s.tune.throat = 1.15f;
            ui::TuneView v(ctl);
            v.setDemo(true);
            v.setDetailed(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("app2_tune_detail.png")) ? 0 : 1;
        }
        {   // recording row: idle, recording, just stopped
            ui::MainView v(ctl);
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            const char* names[5] = { "rec_main_idle.png", "rec_main_recording.png", "rec_main_stopped.png", "rec_main_stopped_long.png",
                                     "rec_main_stopped_problem.png" };
            for (int st = 0; st < 5; ++st) {
                v.setRecordDemo(st);
                failures += saveSnapshot(v, dir.getChildFile(names[st])) ? 0 : 1;
            }
            v.setRecordDemo(5);   // the record key is taken by another program: one line, no settings window
            failures += saveSnapshot(v, dir.getChildFile("rec_main_key_taken.png")) ? 0 : 1;
            // no sound device open (this controller never opens one): the real refusal, nothing is made
            const auto err = ctl.startRecording();
            v.setRecordDemo(-1);
            failures += saveSnapshot(v, dir.getChildFile("rec_main_no_device.png")) ? 0 : 1;
            win::writeStdout("record without a device: '" + err + "' recording=" + juce::String((int) ctl.isRecording()) + "\n");
        }
        {   // 키 조절: the current song (F 장조) moved +2, then while the new key is still being made
            ctl.setSongKeyShift(s.currentSongId, 2);
            // both windows in one state
            auto both = [&](const juce::String& name) {
                // a loaded song is moved on a thread: show the settled state (the busy one is a demo flag)
                for (int k = 0; k < 300 && ctl.engine().mr().keyBusy(); ++k) juce::Thread::sleep(10);
                {
                    ui::MainView v(ctl);
                    v.setDemo(true);
                    v.setSize(v.preferredSize().x, v.preferredSize().y);
                    failures += saveSnapshot(v, dir.getChildFile("key_main_" + name + ".png")) ? 0 : 1;
                }
                ui::SongsView sv(ctl);
                sv.setSize(sv.preferredSize().x, sv.preferredSize().y);
                failures += saveSnapshot(sv, dir.getChildFile("key_songs_" + name + ".png")) ? 0 : 1;
            };
            both("plus2");
            // playing, the moved copy not out yet: still the old key in 키·스케일, only "키 바꾸는 중"
            const int keyNow = s.tune.key;
            s.tune.key = 5;
            singdsp::applyScale(s.tune);
            ctl.keyShiftDemo = true;
            both("busy");
            ctl.keyShiftDemo = false;
            s.tune.key = keyNow;
            singdsp::applyScale(s.tune);
            ctl.setSongKeyShift(s.currentSongId, -6);
            both("minus6");
            ctl.setSongKeyShift(s.currentSongId, 6);
            both("plus6");
            ctl.setSongKeyShift(s.currentSongId, 0);
            both("original");
            ctl.setSongKeyShift(s.currentSongId, 3);   // refused only shows for a key that was asked (not 0)
            ctl.keyRefusedDemo = true;
            both("too_long");
            ctl.keyRefusedDemo = false;
            ctl.setSongKeyShift(s.currentSongId, 0);
            // the long song name (A minor), moved -5
            const auto first = s.currentSongId;
            ctl.selectSong(lib.songs[2].id);
            ctl.setSongKeyShift(s.currentSongId, -5);
            both("long_name");
            ctl.setSongKeyShift(s.currentSongId, 0);
            ctl.selectSong(first);
            win::writeStdout("key shift: tune key back at 0 = " + juce::String(s.tune.key) + "\n");
        }
        failures += snapshotsVoice(ctl, dir);
        failures += snapshotsTone(ctl, dir);
        failures += snapshotsRouting(ctl, dir);
        {
            ui::SettingsView v(ctl, [] { return juce::String(); });
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("rec_settings.png")) ? 0 : 1;
            // a long folder the user picked (deep OneDrive-like path)
            s.recordFolder = "C:\\Example\\" + K("아주 긴 폴더 이름의 예시\\노래방 녹음 모음\\2026년 12월\\친구들과 디스코드에서 부른 노래\\방구석오인페 녹음");
            ctl.settingsChanged();
            v.reload();
            failures += saveSnapshot(v, dir.getChildFile("rec_settings_long.png")) ? 0 : 1;
            s.recordFolder = {};
        }
        {   // a 700 px work area: the window is clamped and the bottom of the main view is reached by scrolling
            ui::AppWindow::testWorkAreaHeight = 700;
            auto* v = new ui::MainView(ctl);
            v->setDemo(true);
            v->setSize(v->preferredSize().x, v->preferredSize().y);
            const int want = v->getHeight();
            ui::AppWindow w("snapshot", v, {});   // never shown
            auto* vp = dynamic_cast<juce::Viewport*>(w.getContentComponent());
            const bool ok = vp != nullptr && w.getHeight() == 700 && v->getHeight() == want && vp->canScrollVertically();
            if (vp != nullptr) {
                vp->setViewPosition(0, want - vp->getViewHeight());
                failures += saveSnapshot(*vp, dir.getChildFile("rec_main_h700_bottom.png")) ? 0 : 1;
            }
            win::writeStdout("work area 700: window h=" + juce::String(w.getHeight()) + " view h=" + juce::String(v->getHeight()) + " (want "
                             + juce::String(want) + ") scrolls=" + juce::String((int) (vp != nullptr && vp->canScrollVertically())) + "\n");
            failures += ok ? 0 : 1;
            ui::AppWindow::testWorkAreaHeight = 0;
        }
        failures += snapshotsViewModes(ctl, dir);
        return failures;
    }

    // 심플 / 고급: every window in both (mode_<window>_simple.png / _advanced.png) and ui_counts.txt: size, the
    // characters shown, and the rendered text ink against its box (largest left/right and above/below offset)
    int snapshotsViewModes(Controller& ctl, const juce::File& dir)
    {
        auto& s = ctl.settings();
        const bool keep = s.advancedView;
        const auto keepPreset = s.voicePreset;
        s.voicePreset = "female";   // 목소리 조절 with its sliders working
        int failures = 0;
        juce::String rep;
        auto sized = [](auto* v) { v->setSize(v->preferredSize().x, v->preferredSize().y); return std::unique_ptr<juce::Component>(v); };
        auto run = [&](const juce::String& name, bool simpleToo, const std::function<std::unique_ptr<juce::Component>()>& make) {
            for (int adv = simpleToo ? 0 : 1; adv < 2; ++adv) {
                s.advancedView = adv == 1;
                auto v = make();
                const auto file = "mode_" + name + (adv == 1 ? "_advanced.png" : "_simple.png");
                failures += saveSnapshot(*v, dir.getChildFile(file)) ? 0 : 1;
                const auto checks = ui::inkChecks(*v);
                float mx = 0.0f, my = 0.0f;
                juce::String off;
                for (const auto& k : checks) {
                    mx = juce::jmax(mx, std::abs(k.dx));
                    my = juce::jmax(my, std::abs(k.dy));
                    if (std::abs(k.dx) > 1.0f || std::abs(k.dy) > 1.0f)
                        off << " {" << k.what << " dx " << juce::String(k.dx, 1) << " dy " << juce::String(k.dy, 1) << "}";
                }
                rep << name << " " << (adv == 1 ? "advanced" : "simple") << " w=" << v->getWidth() << " h=" << v->getHeight()
                    << " chars=" << ui::shownTextChars(*v) << " texts=" << (int) checks.size() << " max_dx=" << juce::String(mx, 1)
                    << " max_dy=" << juce::String(my, 1) << off << "\n";
            }
        };
        run("main", true, [&] { auto* v = new ui::MainView(ctl); v->setDemo(true); return sized(v); });
        run("main_loop", true, [&] {   // another program's sound being sent, a recording just saved
            const auto keepLoop = s.loopApp;
            s.loopApp = "chrome.exe";
            auto* v = new ui::MainView(ctl);
            v->setDemo(true);
            v->setRecordDemo(2);
            s.loopApp = keepLoop;
            return sized(v);
        });
        run("tune", true, [&] { auto* v = new ui::TuneView(ctl); v->setDemo(true); return sized(v); });
        run("tune_detail", false, [&] { auto* v = new ui::TuneView(ctl); v->setDemo(true); v->setDetailed(true); return sized(v); });
        run("tone", true, [&] { auto* v = new ui::ToneView(ctl); v->setDemo(true); return sized(v); });
        run("tone_open", true, [&] { auto* v = new ui::ToneView(ctl); v->setOpen(true); v->setDemo(true); return sized(v); });
        run("settings", true, [&] { auto* v = new ui::SettingsView(ctl, [] { return juce::String(); }); v->setDemo(true); return sized(v); });
        run("routing", true, [&] { auto* v = new ui::RoutingView(ctl); v->setDemo(true); return sized(v); });
        run("harmony", true, [&] { return sized(new ui::HarmonyView(ctl)); });
        run("songs", true, [&] { return sized(new ui::SongsView(ctl)); });
        run("voice_adjust", true, [&] { return sized(new ui::VoiceAdjustView(ctl)); });
        run("setup", true, [&] { auto* v = new ui::SetupView(ctl); auto p = sized(v); v->setStep(1); return p; });
        s.advancedView = keep;
        s.voicePreset = keepPreset;
        dir.getChildFile("ui_counts.txt").replaceWithText(rep);
        win::writeStdout(rep);
        return failures;
    }

    // 소리 길: the settings window's matrix (first run; then headphones on A1, speakers on A2 with the
    // program's sound, a muted bus) and the 자세히 window
    int snapshotsRouting(Controller& ctl, const juce::File& dir)
    {
        int failures = 0;
        auto& s = ctl.settings();
        const auto keep = s;
        auto shot = [&](juce::Component& v, const char* name) { failures += saveSnapshot(v, dir.getChildFile(name)) ? 0 : 1; };
        {
            ui::SettingsView v(ctl, [] { return juce::String(); });
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            shot(v, "route_settings.png");
            ui::RoutingView d(ctl);
            d.setDemo(true);
            d.setSize(d.preferredSize().x, d.preferredSize().y);
            shot(d, "route_detail.png");
        }
        {
            const auto outs = ctl.outputNames();
            juce::String a1, a2;
            for (auto& n : outs) {
                if (AudioIO::isVirtualDevice(n)) continue;
                if (a1.isEmpty()) a1 = n;
                else if (a2.isEmpty()) a2 = n;
            }
            route::setBusDevice(s, BusA1, a1);
            route::setBusDevice(s, BusA2, a2);
            route::setCellOn(s, SrcProg, BusA2, true);
            route::setMrRowOn(s, BusA2, true);
            route::setMrRowGain(s, BusA2, 0.5f);
            route::setCellGain(s, SrcVoice, BusA1, 0.5f);
            route::setBusMute(s, BusA2, true);
            route::setBusGain(s, BusB1, 0.708f);   // -3 dB
            ctl.settingsChanged();
            ui::SettingsView v(ctl, [] { return juce::String(); });
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            shot(v, "route_settings_changed.png");
            ui::RoutingView d(ctl);
            d.setDemo(true);
            d.setSize(d.preferredSize().x, d.preferredSize().y);
            shot(d, "route_detail_changed.png");
            win::writeStdout("routing snapshot: A1='" + a1 + "' A2='" + a2 + "' settings h=" + juce::String(v.getHeight()) + " detail "
                             + juce::String(d.getWidth()) + "x" + juce::String(d.getHeight()) + "\n");
        }
        s = keep;
        ctl.settingsChanged();
        return failures;
    }

    // 목소리 톤: the main window's button row (tone on), the tone window folded (plain, listening, problem,
    // after a match) and with 자세히 open (plain, after a match)
    int snapshotsTone(Controller& ctl, const juce::File& dir)
    {
        auto& s = ctl.settings();
        int failures = 0;
        auto shot = [&](juce::Component& v, const char* name) { failures += saveSnapshot(v, dir.getChildFile(name)) ? 0 : 1; };
        auto fit = [](ui::ToneView& v) { v.setSize(v.preferredSize().x, v.preferredSize().y); };
        {
            ui::ToneView v(ctl);
            v.setDemo(true);
            fit(v);
            shot(v, "tone_simple.png");
            ctl.setToneTilt(6.0f);   // toward 하이
            v.syncNow();             // the change message is async: take the handle's place now
            shot(v, "tone_simple_tilt.png");
            ui::MainView m(ctl);
            m.setDemo(true);
            m.setSize(m.preferredSize().x, m.preferredSize().y);
            m.setDemoMode(Mode::Talk);
            m.syncNow();
            shot(m, "tone_main_button.png");
            win::writeStdout("tone: main view h=" + juce::String(m.getHeight()) + " (tone on: note next to the button)\n");
            ToneMatchStatus st;
            st.state = ToneMatchStatus::State::Listening;
            st.progress = 0.4f;
            st.note = K("평소처럼 10초 말해 보세요");
            ctl.setToneMatchDemo(st);
            v.syncNow();
            shot(v, "tone_listening.png");
            st = {};
            st.state = ToneMatchStatus::State::Failed;
            st.note = K("목소리가 잘 안 들려요. 마이크 가까이에서 다시 해 보세요");
            ctl.setToneMatchDemo(st);
            v.syncNow();
            shot(v, "tone_failed.png");
            ctl.setToneMatchDemo({});
            v.syncNow();
            v.setOpen(true);
            v.setDemo(true);
            fit(v);
            shot(v, "tone_detail.png");
            win::writeStdout("tone: window folded " + juce::String(ui::ToneView::kSimpleH + 72) + " px high, open "
                             + juce::String(v.getHeight()) + " px\n");
        }
        {   // after a match: a made-up result (the real one needs a voice): -1.8 / +2.4 / 0 / +3.1 / +1.2 dB
            ctl.resetTone();
            ToneMatchStatus st;
            st.state = ToneMatchStatus::State::Done;
            st.progress = 1.0f;
            st.hasResult = true;
            st.note = K("맞췄어요. 자세히에서 더 고칠 수 있어요");
            st.before = s.tone;
            const float gains[6] = { 0.0f, -1.8f, 2.4f, 0.0f, 3.1f, 1.2f };
            for (int b = 1; b < 6; ++b) s.tone.bands[(size_t) b].gainDb = st.result.gainDb[(size_t) b] = gains[b];
            for (int k = 0; k < singdsp::ToneMatchResult::kThirds; ++k) {
                const double hz = singdsp::ToneMatcher::thirdOctaveHz(k);
                st.result.used[(size_t) k] = hz >= 100.0 && hz <= 12500.0;
                const double eq = singdsp::VoiceTone::responseDb(s.tone, hz, 48000.0);
                const double before = -eq / 0.65 + 1.2 * std::sin(k * 1.3);
                st.result.beforeDb[(size_t) k] = (float) before;
                st.result.afterDb[(size_t) k] = (float) (before + eq);
            }
            ctl.toneChanged();
            ctl.setToneMatchDemo(st);
            ui::ToneView v(ctl);
            v.setDemo(true);
            fit(v);
            v.syncNow();
            shot(v, "tone_result.png");
            v.setOpen(true);
            v.setDemo(true);
            fit(v);
            shot(v, "tone_detail_result.png");
            ctl.setToneMatchDemo({});
            ctl.resetTone();
        }
        return failures;
    }

    // voice changer: main window with a preset (talk / sing), the list as it opens, the 조절 window
    int snapshotsVoice(Controller& ctl, const juce::File& dir)
    {
        auto& s = ctl.settings();
        s.voicePreset = "female";
        s.voiceAdjust["female"] = { 2, 1.0f };
        ctl.settingsChanged();
        int failures = 0;
        {
            ui::MainView v(ctl);
            v.setDemo(true);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            v.setDemoMode(Mode::Talk);
            failures += saveSnapshot(v, dir.getChildFile("vc_main_talk.png")) ? 0 : 1;
            v.setDemoMode(Mode::Sing);
            failures += saveSnapshot(v, dir.getChildFile("vc_main_sing.png")) ? 0 : 1;
        }
        {   // the open list, drawn item by item with the app's look (a real popup needs a screen)
            struct ListPicture : public juce::Component {
                std::vector<std::pair<juce::String, bool>> rows;   // text, separator
                int ticked = 1;
                void paint(juce::Graphics& g) override
                {
                    auto& lf = getLookAndFeel();
                    lf.drawPopupMenuBackground(g, getWidth(), getHeight());
                    int y = 4, item = 0;
                    for (const auto& r : rows) {
                        int w = 0, h = 0;
                        lf.getIdealPopupMenuItemSize(r.first, r.second, -1, w, h);
                        if (!r.second) ++item;
                        lf.drawPopupMenuItem(g, { 0, y, getWidth(), h }, r.second, true, false, !r.second && item == ticked, false, r.first, {},
                                             nullptr, nullptr);
                        y += h;
                    }
                }
            } pic;
            const auto& list = voicePresets();
            int h = 8;
            for (size_t i = 0; i < list.size(); ++i) {
                if (i > 0 && list[i].group != list[i - 1].group) pic.rows.push_back({ {}, true });
                pic.rows.push_back({ list[i].name(), false });
            }
            pic.ticked = voicePresetIndex(s.voicePreset) + 1;
            for (const auto& r : pic.rows) {
                int w = 0, hh = 0;
                lnf.getIdealPopupMenuItemSize(r.first, r.second, -1, w, hh);
                h += hh;
            }
            pic.setSize(260, h);
            failures += saveSnapshot(pic, dir.getChildFile("vc_list.png")) ? 0 : 1;
        }
        {
            ui::VoiceAdjustView v(ctl);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("vc_adjust.png")) ? 0 : 1;
        }
        {
            s.voiceAdjust["female"] = { 2, 0.8f };   // 굵기 moved to the left: "가늘게 -20%"
            ctl.settingsChanged();
            ui::VoiceAdjustView v(ctl);
            v.setSize(v.preferredSize().x, v.preferredSize().y);
            failures += saveSnapshot(v, dir.getChildFile("vc_adjust_thin.png")) ? 0 : 1;
        }
        s.voicePreset = "original";
        s.voiceAdjust.clear();
        ctl.settingsChanged();
        return failures;
    }

    theme::LookAndFeel lnf;
    std::unique_ptr<Controller> controller;
    std::unique_ptr<Hotkeys> hotkeys, blocker;
    std::unique_ptr<Poller> poller;
    bool testMode = false, quitRequested = false, snapAdvanced = false;
    int pollTicks = 0, shellFails = 0;
    juce::String report;
    std::unique_ptr<ui::TrayIcon> tray;
    std::unique_ptr<ui::AppWindow> mainWin, tuneWin, setupWin, settingsWin, songsWin, harmonyWin, voiceAdjWin, toneWin, routingWin;
};

}  // namespace sm

START_JUCE_APPLICATION(sm::SingModeApp)
