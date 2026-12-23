#include "ui/Views.h"

#include "core/AudioIO.h"
#include "core/VoicePresets.h"

namespace sm::ui {

using namespace sm::theme;

juce::NormalisableRange<double> retuneRange()
{
    return juce::NormalisableRange<double>(
        0.0, 400.0,
        [](double, double, double p) { return 400.0 * std::pow(1.0 - juce::jlimit(0.0, 1.0, p), 3.0); },
        [](double, double, double v) { return 1.0 - std::cbrt(juce::jlimit(0.0, 400.0, v) / 400.0); },
        [](double, double, double v) { return std::round(juce::jlimit(0.0, 400.0, v)); });
}

void styleSlider(juce::Slider& s, juce::Slider::SliderStyle st)
{
    s.setSliderStyle(st);
    s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    s.setScrollWheelEnabled(false);
    if (st == juce::Slider::RotaryHorizontalVerticalDrag)
        s.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    if (st == juce::Slider::LinearBar) s.setSliderSnapsToMousePosition(false);
}

void makePrimary(juce::TextButton& b, bool primary)
{
    b.getProperties().set("primary", primary);
    b.repaint();
}

static juce::String keyScaleText(int id)
{
    static const char* keys[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    if (id == 25) return K("반음계");
    const int k = (id - 1) % 12;
    return juce::String(keys[k]) + (id <= 12 ? K(" 장조") : K(" 단조"));
}

int keyScaleId(int key, singdsp::Scale scale)
{
    if (scale == singdsp::Scale::Chromatic) return 25;
    return juce::jlimit(0, 11, key) + 1 + (scale == singdsp::Scale::Minor ? 12 : 0);
}

static int keyScaleId(const singdsp::TuneParams& t) { return keyScaleId(t.key, t.scale); }

juce::String keyScaleName(int key, singdsp::Scale scale) { return keyScaleText(keyScaleId(key, scale)); }

juce::String keyShiftText(int shift)
{
    if (shift == 0) return "0";
    return shift > 0 ? "+" + juce::String(shift) : K("\xe2\x88\x92") + juce::String(-shift);
}

juce::String keyShiftResult(int key, singdsp::Scale scale, int shift)
{
    if (scale == singdsp::Scale::Chromatic) return {};
    const auto from = keyScaleName(key, scale);
    if (shift == 0) return from;
    return from + K(" \xe2\x86\x92 ") + keyScaleName(Song::effectiveKey(key, shift), scale);
}

static juce::String keyBusyText() { return K("키 바꾸는 중"); }
static juce::String keyRefusedText() { return K("10분 넘는 곡은 못 바꿔요"); }

juce::String keyShiftStatus(const Song& song, bool busy, bool refused)
{
    if (busy) return keyBusyText();
    if (refused) return keyRefusedText();
    return keyShiftResult(song.key, song.scale, song.keyShift);
}

juce::StringArray keyShiftStatusTexts()
{
    juce::StringArray all { keyBusyText(), keyRefusedText() };
    for (auto sc : { singdsp::Scale::Major, singdsp::Scale::Minor })
        for (int k = 0; k < 12; ++k)
            for (int sh = Song::kMinKeyShift; sh <= Song::kMaxKeyShift; ++sh) all.addIfNotAlreadyThere(keyShiftResult(k, sc, sh));
    return all;
}

void fillKeyScaleBox(juce::ComboBox& box)
{
    for (int id = 1; id <= 12; ++id) box.addItem(keyScaleText(id), id);
    box.addSeparator();
    for (int id = 13; id <= 24; ++id) box.addItem(keyScaleText(id), id);
    box.addSeparator();
    box.addItem(keyScaleText(25), 25);
    box.getProperties().set("fontPx", 14.0);
}

void keyScaleFromId(int id, int& key, singdsp::Scale& scale)
{
    if (id <= 0) return;
    scale = id == 25 ? singdsp::Scale::Chromatic : (id <= 12 ? singdsp::Scale::Major : singdsp::Scale::Minor);
    if (id != 25) key = (id - 1) % 12;
}

static juce::String mmss(double s)
{
    const int t = juce::jmax(0, (int) s);
    return juce::String(t / 60) + ":" + juce::String(t % 60).paddedLeft('0', 2);
}

// ------------------------------------------------------------------
MainView::MainView(Controller& c)
    : ctl(c),
      modeSeg({ { K("말"), "F10" }, { K("노래"), "F9" } }, true)
{
    for (auto* p : { &modePlate, &songPlate, &voicePlate }) addAndMakeVisible(p);
    addAndMakeVisible(header);
    menuBtn.setSize(64, 28);
    menuBtn.getProperties().set("fontPx", 13.0);
    menuBtn.getProperties().set("radius", 6.0);
    // [심플 | 고급] and 메뉴 as one group on the header's right
    viewSeg.setSize(104, 28);
    headRight.setSize(viewSeg.getWidth() + 8 + menuBtn.getWidth(), 28);
    headRight.addAndMakeVisible(viewSeg);
    headRight.addAndMakeVisible(menuBtn);
    viewSeg.setTopLeftPosition(0, 0);
    menuBtn.setTopLeftPosition(viewSeg.getRight() + 8, 0);
    header.setRight(&headRight);
    viewSeg.onChange = [this](int i) {
        ctl.setAdvancedView(i == 1);   // every other window follows on the change message
        applyViewMode();
    };
    menuBtn.onClick = [this] {
        juce::PopupMenu m;
        m.addItem(1, K("설정"));
        m.addItem(2, K("처음 설정"));
        m.addItem(3, K("오토튠"));
        m.addItem(5, K("곡 준비"));
        m.addItem(6, K("화음 설정"));
        m.addSeparator();
        m.addItem(4, K("끝내기"));
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&menuBtn).withMinimumWidth(140),
                        [this](int r) {
                            if (r == 1 && onOpenSettings) onOpenSettings();
                            if (r == 2 && onOpenSetup) onOpenSetup();
                            if (r == 3 && onOpenTune) onOpenTune();
                            if (r == 4 && onQuit) onQuit();
                            if (r == 5 && onOpenSongs) onOpenSongs();
                            if (r == 6 && onOpenHarmony) onOpenHarmony();
                        });
    };

    addAndMakeVisible(modeSeg);
    modeSeg.onChange = [this](int i) { ctl.setMode(i == 1 ? Mode::Sing : Mode::Talk); };
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &latLabel, &latValue, &sendLabel, &sendValue })
        addAndMakeVisible(comp);

    // ---- 소리 크기
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &micL, &voiceL, &sendTotalL, &micGain, &voiceVol, &micGainV,
                                       &voiceVolV, &micMeter, &voiceMeter, &mrMeter, &sendMeter, &levelHint })
        addAndMakeVisible(comp);
    for (auto* m : { &micMeter, &voiceMeter, &mrMeter, &sendMeter }) m->setTooltip(levelHint.text());
    auto dbText = [](double v) {
        const int d = juce::roundToInt(v);
        return (d > 0 ? "+" : "") + juce::String(d) + " dB";
    };
    styleSlider(micGain);
    micGain.setRange(-24.0, 12.0, 1.0);
    micGain.setDoubleClickReturnValue(true, 0.0);
    micGain.onValueChange = [this, dbText] {
        ctl.settings().micGainDb = (float) micGain.getValue();
        micGainV.setText(dbText(micGain.getValue()));
        ctl.settingsChanged();
    };
    styleSlider(voiceVol);
    voiceVol.setRange(-24.0, 6.0, 1.0);
    voiceVol.setDoubleClickReturnValue(true, 0.0);
    voiceVol.onValueChange = [this, dbText] {
        ctl.settings().voiceVolumeDb = (float) voiceVol.getValue();
        voiceVolV.setText(dbText(voiceVol.getValue()));
        ctl.settingsChanged();
    };

    addAndMakeVisible(songBox);
    songBox.getProperties().set("fontPx", 14.0);
    songBox.setTextWhenNothingSelected(K("곡을 골라 주세요"));
    songBox.setTextWhenNoChoicesAvailable(K("곡 준비에서 곡을 더해 주세요"));
    songBox.onChange = [this] {
        const int id = songBox.getSelectedId();
        const auto& list = ctl.songs().songs;
        if (id >= 1 && id <= (int) list.size() && list[(size_t) id - 1].id != ctl.settings().currentSongId)
            ctl.selectSong(list[(size_t) id - 1].id);
    };
    for (auto* b : { &playBtn, &stopBtn, &openBtn, &songsBtn }) addAndMakeVisible(b);
    songsBtn.onClick = [this] { if (onOpenSongs) onOpenSongs(); };
    makePrimary(playBtn);
    playBtn.onClick = [this] {
        auto& mr = ctl.engine().mr();
        if (!mr.isLoaded()) { chooseFile(); return; }
        if (!mr.isPlaying() && ctl.mode() == Mode::Talk) ctl.setMode(Mode::Sing);
        mr.togglePlay();
        refresh();
    };
    stopBtn.onClick = [this] { ctl.engine().mr().stop(); refresh(); };
    openBtn.onClick = [this] { chooseFile(); };
    addAndMakeVisible(progress);
    progress.onSeek = [this](float v) {
        auto& mr = ctl.engine().mr();
        if (mr.isLoaded()) mr.seekSeconds(v * mr.lengthSeconds());
    };
    addAndMakeVisible(timeText);
    addAndMakeVisible(shiftL);
    addAndMakeVisible(shiftStatus);
    shift.addTo(*this);
    shift.onStep = [this](int d) {
        if (const auto* song = ctl.currentSong()) ctl.setSongKeyShift(song->id, song->keyShift + d);
        refreshShift();
    };
    addAndMakeVisible(mrVolLabel);
    styleSlider(mrVol);
    mrVol.setRange(0.0, 100.0, 1.0);
    mrVol.onValueChange = [this] {
        ctl.settings().mrVolume = (float) mrVol.getValue() / 100.0f;
        mrVolValue.setText(juce::String((int) mrVol.getValue()) + "%");
        ctl.settingsChanged();
    };
    addAndMakeVisible(mrVol);
    addAndMakeVisible(mrVolValue);
    styleSlider(hVol);
    hVol.setRange(0.0, 100.0, 1.0);
    hVol.onValueChange = [this] {
        ctl.settings().harmonyTrackVolume = (float) hVol.getValue() / 100.0f;
        hVolValue.setText(juce::String((int) hVol.getValue()) + "%");
        ctl.settingsChanged();
    };
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &hVolLabel, &hVol, &hVolValue }) addChildComponent(comp);

    // ---- recording
    addAndMakeVisible(recL);
    addAndMakeVisible(recBtn);
    addAndMakeVisible(recStatus);
    recStatus.setEllipsis(true);
    recBtn.onClick = [this] { if (!demo) ctl.toggleRecording(); refreshRecord(); };
    recOpen.getProperties().set("fontPx", 13.0);
    recOpen.getProperties().set("radius", 6.0);
    recOpen.onClick = [this] {
        const auto f = ctl.recordStatus().folder;
        if (f.isDirectory()) f.startAsProcess();
    };
    addChildComponent(recOpen);

    // ---- other program's sound
    addAndMakeVisible(loopFold);
    loopFold.onToggle = [this](bool open) { setLoopOpen(open); };
    loopApp.getProperties().set("fontPx", 14.0);
    loopApp.onChange = [this] {
        const int id = loopApp.getSelectedId();
        if (id == 1) ctl.setLoopApp({});
        else if (id >= 2 && id - 2 < (int) appExes.size()) ctl.setLoopApp(appExes[(size_t) id - 2]);
    };
    loopRefresh.onClick = [this] { fillApps(); };
    addChildComponent(loopSimpleL);
    addChildComponent(loopOffBtn);
    loopOffBtn.onClick = [this] {   // the same as "보내지 않음" in the list (고급)
        loopApp.setSelectedId(1, juce::dontSendNotification);
        ctl.setLoopApp({});
    };
    styleSlider(loopVol);
    loopVol.setRange(0.0, 100.0, 1.0);
    loopVol.onValueChange = [this] {
        ctl.settings().loopVolume = (float) loopVol.getValue() / 100.0f;
        loopVolValue.setText(juce::String((int) loopVol.getValue()) + "%");
        ctl.settingsChanged();
    };
    styleSlider(loopSync);
    loopSync.setRange(-200.0, 200.0, 1.0);
    loopSync.setDoubleClickReturnValue(true, 0.0);
    loopSync.onValueChange = [this] {
        ctl.settings().loopOffsetMs = (float) loopSync.getValue();
        const int v = (int) loopSync.getValue();
        loopSyncValue.setText((v > 0 ? "+" : "") + juce::String(v) + " ms");
        ctl.settingsChanged();
    };
    loopTalk.onChange = [this](bool on) { ctl.settings().loopInTalk = on; ctl.settingsChanged(); };
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &loopAppL, &loopVolL, &loopSyncL, &loopTalkL, &loopApp, &loopRefresh,
                                       &loopVol, &loopSync, &loopVolValue, &loopSyncValue, &loopTalk, &loopNote })
        addChildComponent(comp);
    addChildComponent(duckNote);

    for (juce::Component* comp : std::initializer_list<juce::Component*> { &retuneLabel, &retune, &retuneValue, &keyLabel, &keyScale, &reverbLabel, &reverb,
                                       &reverbValue, &harmonyLabel, &harmony, &harmonyBtn, &tuneBtn })
        addAndMakeVisible(comp);
    styleSlider(retune);
    retune.setNormalisableRange(retuneRange());
    retune.onValueChange = [this] {
        ctl.settings().tune.retuneSpeed = (float) retune.getValue();
        retuneValue.setText(juce::String((int) retune.getValue()) + " ms");
        ctl.settingsChanged();
    };
    for (int id = 1; id <= 12; ++id) keyScale.addItem(keyScaleText(id), id);
    keyScale.addSeparator();
    for (int id = 13; id <= 24; ++id) keyScale.addItem(keyScaleText(id), id);
    keyScale.addSeparator();
    keyScale.addItem(keyScaleText(25), 25);
    keyScale.getProperties().set("fontPx", 14.0);
    keyScale.onChange = [this] {
        const int id = keyScale.getSelectedId();
        if (id <= 0) return;
        auto& t = ctl.settings().tune;
        t.scale = id == 25 ? singdsp::Scale::Chromatic : (id <= 12 ? singdsp::Scale::Major : singdsp::Scale::Minor);
        if (id != 25) t.key = (id - 1) % 12;
        singdsp::applyScale(t);
        ctl.settingsChanged();
    };
    styleSlider(reverb);
    reverb.setRange(0.0, 100.0, 1.0);
    reverb.onValueChange = [this] {
        ctl.settings().reverb = (float) reverb.getValue() / 100.0f;
        reverbValue.setText(juce::String((int) reverb.getValue()) + "%");
        ctl.settingsChanged();
    };
    harmony.onChange = [this](bool on) { ctl.settings().harmony = on; ctl.settingsChanged(); };
    harmonyBtn.getProperties().set("fontPx", 13.0);
    harmonyBtn.getProperties().set("radius", 6.0);
    harmonyBtn.onClick = [this] { if (onOpenHarmony) onOpenHarmony(); };
    tuneBtn.onClick = [this] { if (onOpenTune) onOpenTune(); };

    // ---- voice changer
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &changerLabel, &voiceBox, &voiceAdjBtn }) addAndMakeVisible(comp);
    fillVoiceBox();
    voiceBox.onChange = [this] {
        const int i = voiceBox.getSelectedId() - 1;
        const auto& list = voicePresets();
        if (i < 0 || i >= (int) list.size() || ctl.settings().voicePreset == list[(size_t) i].id) return;
        ctl.settings().voicePreset = list[(size_t) i].id;
        ctl.settingsChanged();
    };
    voiceAdjBtn.getProperties().set("fontPx", 13.0);
    voiceAdjBtn.getProperties().set("radius", 6.0);
    voiceAdjBtn.onClick = [this] { if (onOpenVoiceAdjust) onOpenVoiceAdjust(); };

    // ---- 목소리 톤: the tone window (handle, 목소리 맞추기, the six bands)
    addAndMakeVisible(toneBtn);
    addAndMakeVisible(toneState);
    toneBtn.onClick = [this] { if (onOpenTone) onOpenTone(); };

    fillSongs();
    fillApps();
    pullFromSettings();
    ctl.addChangeListener(this);
    applyViewMode();
    refresh();
    startTimerHz(30);
}

// 심플: the everyday controls only, no numbers (they are in the tooltips); 고급: everything
void MainView::applyViewMode()
{
    simple = simpleView(ctl);
    viewSeg.setSelected(simple ? 0 : 1);
    const bool adv = !simple;
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &micGainV, &voiceVolV, &mrVolValue, &levelHint, &latLabel, &latValue,
                                       &sendLabel, &sendValue, &openBtn, &timeText, &loopFold, &retuneLabel, &retune, &retuneValue,
                                       &keyLabel, &keyScale, &reverbValue, &harmonyBtn })
        comp->setVisible(adv);
    hVolValue.setVisible(adv && showHarmonyTrack);
    const bool loopRowsShown = adv && loopFold.isOpen();
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &loopAppL, &loopVolL, &loopSyncL, &loopTalkL, &loopApp, &loopRefresh,
                                       &loopVol, &loopSync, &loopVolValue, &loopSyncValue, &loopTalk, &loopNote })
        comp->setVisible(loopRowsShown);
    duckNote.setVisible(loopRowsShown && duckRow);
    loopSimpleRow = simple && ctl.settings().loopApp.isNotEmpty();
    loopSimpleL.setVisible(loopSimpleRow);
    loopOffBtn.setVisible(loopSimpleRow);
    refreshShift();
    refreshRecord();
    updateTips();
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
    repaint();
}

// the numbers 심플 hides, on mouse-over (the same texts 고급 shows next to the controls)
void MainView::updateTips()
{
    micGain.setTooltip(micL.text() + " " + micGainV.text());
    voiceVol.setTooltip(voiceL.text() + " " + voiceVolV.text());
    mrVol.setTooltip(mrVolLabel.text() + " " + mrVolValue.text());
    hVol.setTooltip(hVolLabel.text() + " " + hVolValue.text());
    reverb.setTooltip(reverbLabel.text() + " " + reverbValue.text());
    const auto* song = ctl.currentSong();
    const auto key = song != nullptr ? keyShiftResult(song->key, song->scale, song->keyShift) : juce::String();
    shift.minus.setTooltip(key);
    shift.plus.setTooltip(key);
    recBtn.setTooltip(K("누르거나 ") + hotkeyToText(ctl.settings().recordKey));
    progress.setTooltip(timeText.text());
}

MainView::~MainView()
{
    ctl.removeChangeListener(this);
}

void MainView::chooseFile()
{
    chooser = std::make_unique<juce::FileChooser>(K("MR 파일 열기"), juce::File(ctl.settings().lastMrFile),
                                                  "*.wav;*.mp3;*.flac");
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                         [this](const juce::FileChooser& fc) {
                             const auto f = fc.getResult();
                             if (f.existsAsFile()) ctl.openMr(f);
                         });
}

// The song box lists the prepared songs; a file opened on its own ("열기") is shown as an
// extra first entry. Rebuilt only when something it shows changes.
void MainView::fillSongs()
{
    const auto& list = ctl.songs().songs;
    auto& mr = ctl.engine().mr();
    const bool single = ctl.settings().currentSongId.isEmpty() && mr.isLoaded();
    juce::String sig = ctl.settings().currentSongId + "|" + (single ? mr.title() : juce::String());
    for (const auto& s : list) sig << "|" << s.id << s.title << (int) s.mrMissing() << (int) s.harmonyMissing();
    if (sig == songSig) return;
    songSig = sig;

    songBox.clear(juce::dontSendNotification);
    int selId = 0;
    if (single) {
        songBox.addItem(mr.title() + K(" (파일)"), 1000);
        selId = 1000;
        if (!list.empty()) songBox.addSeparator();
    }
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& s = list[i];
        juce::String t = s.title;
        if (s.mrMissing()) t << K(" - 파일 없음");
        else if (s.harmonyMissing()) t << K(" - 화음 파일 없음");
        songBox.addItem(t, (int) i + 1);
        if (s.id == ctl.settings().currentSongId) selId = (int) i + 1;
    }
    songBox.setSelectedId(selId, juce::dontSendNotification);
}

// 원래 목소리, then people / characters / devices with a line between the groups
void MainView::fillVoiceBox()
{
    voiceBox.clear(juce::dontSendNotification);
    voiceBox.getProperties().set("fontPx", 14.0);
    const auto& list = voicePresets();
    for (size_t i = 0; i < list.size(); ++i) {
        if (i > 0 && list[i].group != list[i - 1].group) voiceBox.addSeparator();
        voiceBox.addItem(list[i].name(), (int) i + 1);
    }
}

// programs that are making sound right now (render sessions), Discord and SingMode left out
void MainView::fillApps()
{
    const auto& want = ctl.settings().loopApp;
    appExes.clear();
    loopApp.clear(juce::dontSendNotification);
    loopApp.addItem(K("보내지 않음"), 1);
    int selId = 1;
    if (demo) {   // snapshots: a program that is playing
        appExes.push_back(want);
        loopApp.addItem(K("Google Chrome (소리 남)"), 2);
        loopApp.setSelectedId(2, juce::dontSendNotification);
        return;
    }
    bool found = want.isEmpty();
    for (const auto& a : ctl.audioApps()) {
        if (win::isExcludedApp(a.exe)) continue;
        appExes.push_back(a.exe);
        const int id = (int) appExes.size() + 1;
        loopApp.addItem(a.name + (a.playing ? K(" (소리 남)") : juce::String()), id);
        if (a.exe.equalsIgnoreCase(want)) { selId = id; found = true; }
    }
    if (!found) {   // the chosen program is not running now: keep it chosen, say so
        appExes.push_back(want);
        const int id = (int) appExes.size() + 1;
        loopApp.addItem(want + K(" (꺼져 있음)"), id);
        selId = id;
    }
    loopApp.setSelectedId(selId, juce::dontSendNotification);
}

void MainView::updateLoopSimpleRow()
{
    const bool row = simple && ctl.settings().loopApp.isNotEmpty();
    if (row == loopSimpleRow) return;
    loopSimpleRow = row;
    loopSimpleL.setVisible(row);
    loopOffBtn.setVisible(row);
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
}

void MainView::setLoopOpen(bool open)
{
    loopFold.setOpen(open);
    if (open) fillApps();
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &loopAppL, &loopVolL, &loopSyncL, &loopTalkL, &loopApp, &loopRefresh,
                                       &loopVol, &loopSync, &loopVolValue, &loopSyncValue, &loopTalk, &loopNote })
        comp->setVisible(open && !simple);
    duckNote.setVisible(open && duckRow && !simple);
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
}

void MainView::pullFromSettings()
{
    const auto& s = ctl.settings();
    hVol.setValue(s.harmonyTrackVolume * 100.0, juce::dontSendNotification);
    hVolValue.setText(juce::String(juce::roundToInt(s.harmonyTrackVolume * 100.0f)) + "%");
    loopVol.setValue(s.loopVolume * 100.0, juce::dontSendNotification);
    loopVolValue.setText(juce::String(juce::roundToInt(s.loopVolume * 100.0f)) + "%");
    loopSync.setValue(s.loopOffsetMs, juce::dontSendNotification);
    {
        const int v = juce::roundToInt(s.loopOffsetMs);
        loopSyncValue.setText((v > 0 ? "+" : "") + juce::String(v) + " ms");
    }
    loopTalk.setOn(s.loopInTalk);
    retune.setValue(s.tune.retuneSpeed, juce::dontSendNotification);
    retuneValue.setText(juce::String((int) s.tune.retuneSpeed) + " ms");
    keyScale.setSelectedId(keyScaleId(s.tune), juce::dontSendNotification);
    reverb.setValue(s.reverb * 100.0, juce::dontSendNotification);
    reverbValue.setText(juce::String(juce::roundToInt(s.reverb * 100.0f)) + "%");
    micGain.setValue(s.micGainDb, juce::dontSendNotification);
    voiceVol.setValue(s.voiceVolumeDb, juce::dontSendNotification);
    for (const auto& p : { std::make_pair(&micGainV, s.micGainDb), std::make_pair(&voiceVolV, s.voiceVolumeDb) }) {
        const int d = juce::roundToInt(p.second);
        p.first->setText((d > 0 ? "+" : "") + juce::String(d) + " dB");
    }
    mrVol.setValue(s.mrVolume * 100.0, juce::dontSendNotification);
    mrVolValue.setText(juce::String(juce::roundToInt(s.mrVolume * 100.0f)) + "%");
    harmony.setOn(s.harmony);
    {   // a preset other than 원래 목소리 shows in the accent colour; 조절 only does something then
        const int vi = voicePresetIndex(s.voicePreset);
        voiceBox.setSelectedId(vi + 1, juce::dontSendNotification);
        const bool changed = vi != 0;
        if ((bool) voiceBox.getProperties().getWithDefault("active", false) != changed) {
            voiceBox.getProperties().set("active", changed);
            voiceBox.repaint();
        }
        voiceAdjBtn.setEnabled(changed);
    }
    modeSeg.setItemText(0, K("말"), hotkeyToText(s.talkKey));
    modeSeg.setItemText(1, K("노래"), hotkeyToText(s.singKey));
}

void MainView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (simple != simpleView(ctl)) applyViewMode();
    pullFromSettings();
    if (!demo) fillSongs();
    refresh();
}

void MainView::timerCallback() { refresh(); }

void MainView::refreshRecord()
{
    RecordStatus rs;
    if (recDemo >= 0) {   // snapshots
        rs.recording = recDemo == 1;
        rs.seconds = recDemo == 1 ? 42.0 : 187.0;
        const auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory);
        if (recDemo == 2) rs.folder = tmp.getChildFile(K("2026-12-03_214501_노래 1"));
        if (recDemo == 3)   // the longest name a recording folder can get (40-character song name)
            rs.folder = tmp.getChildFile(K("2026-12-03_214501_") + juce::String::repeatedString(K("아주긴곡제목"), 7).substring(0, 40));
        if (recDemo == 4) {   // stopped by a problem: yellow line
            rs.folder = tmp.getChildFile(K("2026-12-03_214501_노래 1"));
            rs.note = K("장치가 빠져 멈춤 · 끊김 2회");
            rs.problem = true;
        }
    } else {
        rs = ctl.recordStatus();
    }
    const auto key = hotkeyToText(ctl.settings().recordKey);
    // the record key could not be registered (taken by another program, or same as F9/F10)
    const juce::String keyProblem = recDemo == 5 ? hotkeyToText(ctl.settings().recordKey) + K(" 키를 다른 프로그램이 쓰고 있어요")
                                                 : ctl.recordKeyProblem;
    const juce::Colour warn(0xffe0b050);
    recBtn.set(rs.recording, rs.recording ? mmss(rs.seconds) : K("녹음"));
    bool showOpen = false, isWarn = false, isSaved = false;
    if (rs.recording) {
        if (rs.dropEvents > 0) {
            recStatus.setText(K("끊김 ") + juce::String(rs.dropEvents) + K("회"));
            recStatus.setColour(warn);
            isWarn = true;
        } else {
            recStatus.setText(keyProblem.isEmpty() ? K("녹음 중 · ") + key + K(" 로 멈춤") : K("녹음 중"));
            recStatus.setColour(theme::sub);
        }
    } else if (rs.note.isNotEmpty() && rs.problem) {
        recStatus.setText(rs.note);
        recStatus.setColour(warn);
        isWarn = true;
        showOpen = rs.folder != juce::File();
    } else if (rs.folder != juce::File()) {
        recStatus.setText(rs.folder.getFileName());
        recStatus.setColour(theme::text);
        showOpen = true;
        isSaved = true;
    } else if (keyProblem.isNotEmpty()) {
        recStatus.setText(keyProblem);
        recStatus.setColour(warn);
        isWarn = true;
    } else {
        recStatus.setText(K("누르거나 ") + key);
        recStatus.setColour(theme::sub);
    }
    // 심플: only a problem or "저장됨" is written next to the button (the key and the folder are in the tooltips)
    recOpen.setTooltip(rs.folder != juce::File() ? rs.folder.getFullPathName() : juce::String());
    if (simple && isSaved) recStatus.setText(K("저장됨"));
    else if (simple && !isWarn) recStatus.setText({});
    if (showOpen != recOpenShown) {
        recOpenShown = showOpen;
        recOpen.setVisible(showOpen);
        resized();
    }
}

// meters: atomics read on the UI timer; a clip keeps the red lamp on for 1.5 s
void MainView::refreshLevels()
{
    LevelMeter* m[4] = { &micMeter, &voiceMeter, &mrMeter, &sendMeter };
    if (demo) {
        const float dbs[4] = { -14.0f, -10.0f, -8.0f, -4.0f };
        for (int i = 0; i < 4; ++i) m[i]->set(juce::Decibels::decibelsToGain(dbs[i]), i == 0);
        return;
    }
    auto& e = ctl.engine();
    const double now = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < 4; ++i) {
        const int c = e.clipCount(i);
        if (lastClip[i] >= 0 && c != lastClip[i]) clipUntil[i] = now + 1500.0;
        lastClip[i] = c;
        m[i]->set(e.meterPeak(i), now < clipUntil[i]);
    }
}

void MainView::refreshShift()
{
    // only a song from the list has a key setting (a file opened on its own plays as it is)
    const auto* song = ctl.currentSong();
    shift.set(song != nullptr ? song->keyShift : 0, song != nullptr);
    juce::String st = song != nullptr ? keyShiftStatus(*song, ctl.keyShiftBusy(), ctl.keyShiftRefused()) : juce::String();
    if (simple && song != nullptr && !ctl.keyShiftBusy() && !ctl.keyShiftRefused()) st = {};   // 심플: the key is in the tooltip
    shiftStatus.setText(st);
}

// one line under the buttons: listening (with a bar), the result, a problem, or what is applied now
void MainView::refreshTone()
{
    // a short note next to the button while the tone changes the voice (or 목소리 맞추기 listens)
    const auto t = ctl.appliedTone();
    const bool listening = ctl.toneMatch().state == ToneMatchStatus::State::Listening;
    toneState.setText(listening ? K("맞추는 중") : (!t.bypass && !t.isNeutral()) ? K("톤 켜짐") : juce::String());
}

void MainView::refresh()
{
    modeSeg.setSelected(ctl.mode() == Mode::Sing ? 1 : 0);
    refreshRecord();
    refreshShift();
    refreshTone();

    // harmony track volume: only next to the MR volume when the song has a harmony track
    const auto* song = ctl.currentSong();
    const bool showH = demo || (song != nullptr && song->hasHarmony() && ctl.engine().mr().hasHarmony());
    if (showH != showHarmonyTrack) {   // its own row in the song plate: the window height changes
        showHarmonyTrack = showH;
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &hVolLabel, &hVol }) comp->setVisible(showH);
        hVolValue.setVisible(showH && !simple);
        if (onSizeChanged) onSizeChanged();
        else setSize(preferredSize().x, preferredSize().y);
        resized();
    }
    refreshLevels();
    updateTips();

    // other program's sound: status on the fold row and below the rows
    {
        const auto ls = ctl.loopStatus();
        juce::String name;
        if (ls.wanted) {
            const int id = loopApp.getSelectedId();
            name = id >= 2 ? loopApp.getItemText(loopApp.indexOfItemId(id)).upToFirstOccurrenceOf(" (", false, false) : ctl.settings().loopApp;
        }
        juce::String fold = !ls.wanted ? K("보내지 않음") : name + " · " + ls.note;
        if (demo) fold = K("Google Chrome · 잡는 중");
        loopFold.setStatus(fold);
        loopSimpleL.setText(K("다른 프로그램 소리 · ") + (demo ? juce::String("Google Chrome") : name.isNotEmpty() ? name : ctl.settings().loopApp));
        updateLoopSimpleRow();
        const int autoMs = juce::roundToInt(demo ? 45.0 : ls.autoDelayMs);
        // the capture FIFO itself holds the sound back ~25 ms: a smaller total (short mic latency, negative
        // offset) cannot be reached, so say what is really applied instead of the wanted value
        const double wantMs = ls.autoDelayMs + ctl.settings().loopOffsetMs;
        juce::String note = K("보내는 곳에만 섞음 · 자동 ") + juce::String(autoMs) + K(" ms 늦춤");
        if (!demo && ls.capturing && ls.appliedMs > wantMs + 1.0)
            note << K(" · 최소 ") << juce::roundToInt(ls.appliedMs) << " ms";
        loopNote.setText(note);

        // Windows ducking is not "do nothing": one line while the rows are open (demo: always, to check the layout)
        const bool duck = demo || ls.duckingWarning;
        if (duck != duckRow) {
            duckRow = duck;
            duckNote.setVisible(duck && loopFold.isOpen() && !simple);
            if (loopFold.isOpen()) {
                if (onSizeChanged) onSizeChanged();
                else setSize(preferredSize().x, preferredSize().y);
                resized();
            }
        }
    }

    if (demo) {
        modeSeg.setSelected(demoMode == Mode::Sing ? 1 : 0);
        latValue.setText("12 ms");
        sendValue.setText("CABLE Input");
        progress.setValue(0.38f);
        timeText.setText("1:24 / 3:41");
        return;
    }

    const auto li = ctl.latency();
    const auto st = ctl.deviceStatus();
    if (li.running) {
        latLabel.setText(K("지연 (측정 중)"));
        latValue.setText("...");
    } else if (!st.mainOpen) {
        latLabel.setText(K("지연"));
        latValue.setText("-");
    } else if (li.measured) {
        latLabel.setText(K("지연 (측정값)"));
        latValue.setText(juce::String(juce::roundToInt(li.totalMs)) + " ms");
    } else {
        latLabel.setText(K("지연 (추정)"));
        latValue.setText(K("약 ") + juce::String(juce::roundToInt(li.totalMs)) + " ms");
    }

    if (!ctl.audioEnabled()) sendValue.setText(K("소리 꺼짐"));
    else if (!ctl.cableInstalled()) sendValue.setText(K("가상 케이블 없음"));
    else if (!st.mainOpen || !st.hasOutput) sendValue.setText(st.mainError.isNotEmpty() ? st.mainError : K("꺼짐"));
    else sendValue.setText(ctl.settings().outputName);

    auto& mr = ctl.engine().mr();
    if (++songTick >= 30) { songTick = 0; fillSongs(); }   // once a second: a load finishing, a file going missing
    if (mr.isLoaded()) {
        const double len = mr.lengthSeconds(), pos = mr.positionSeconds();
        progress.setValue(len > 0 ? (float) (pos / len) : 0.0f);
        timeText.setText(mmss(pos) + " / " + mmss(len));
    } else {
        progress.setValue(0.0f);
        timeText.setText(mr.hasError() ? K("열 수 없음") : "0:00 / 0:00");
    }
    const auto playText = mr.isPlaying() ? K("멈춤") : K("재생");
    if (playBtn.getButtonText() != playText) playBtn.setButtonText(playText);
}

void MainView::paint(juce::Graphics& g) { g.fillAll(panel); }

void MainView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);

    // ---- plate 1: switch + status
    // switch, the four level rows (+ one hint line), latency and send status (심플: the level rows only, no values)
    modePlate.setBounds(r.removeFromTop(simple ? 16 + 64 + 14 + 4 * 30 + 3 * 10 + 16 : 16 + 64 + 14 + 4 * 30 + 3 * 10 + 4 + 18 + 12 + 2 * 22 + 8 + 16));
    r.removeFromTop(12);
    {
        auto c = modePlate.getBounds().reduced(Plate::pad);
        modeSeg.setBounds(c.removeFromTop(64).withSizeKeepingCentre(420, 64));
        c.removeFromTop(14);
        auto grid = c.withSizeKeepingCentre(460, c.getHeight());
        auto levelRow = [&grid, this](Text& label, juce::Component* slider, Text* value, LevelMeter& meter) {
            auto rr = grid.removeFromTop(30);
            grid.removeFromTop(10);
            label.setBounds(rr.removeFromLeft(72));
            rr.removeFromLeft(12);
            meter.setBounds(rr.removeFromRight(slider != nullptr ? 96 : rr.getWidth()).withSizeKeepingCentre(slider != nullptr ? 96 : rr.getWidth(), 10));
            if (slider == nullptr) return;
            rr.removeFromRight(12);
            if (!simple) value->setBounds(rr.removeFromRight(56));
            slider->setBounds(rr.withTrimmedRight(8));
        };
        levelRow(micL, &micGain, &micGainV, micMeter);
        levelRow(voiceL, &voiceVol, &voiceVolV, voiceMeter);
        levelRow(mrVolLabel, &mrVol, &mrVolValue, mrMeter);
        {
            auto rr = grid.removeFromTop(30);
            sendTotalL.setBounds(rr.removeFromLeft(72 + 12));
            sendMeter.setBounds(rr.withSizeKeepingCentre(rr.getWidth(), 10));
        }
        if (!simple) {
            grid.removeFromTop(4);
            levelHint.setBounds(grid.removeFromTop(18));
            grid.removeFromTop(12);
            const int valW = 150, gap = 16;
            auto r1 = grid.removeFromTop(22);
            grid.removeFromTop(8);
            auto r2 = grid.removeFromTop(22);
            latValue.setBounds(r1.removeFromRight(valW));
            latLabel.setBounds(r1.withTrimmedRight(gap));
            sendValue.setBounds(r2.removeFromRight(valW + 60));
            sendLabel.setBounds(r2.withTrimmedRight(gap));
        }
    }

    // ---- plate 2: song (심플: no 열기, no time, no loop fold)
    const int loopH = !simple && loopFold.isOpen() ? loopRows() * 40 : 0;
    songPlate.setBounds(r.removeFromTop(16 + 26 + 36 + 12 + 22 + 10 + 30 + (showHarmonyTrack ? 10 + 30 : 0) + 10 + 30 + (simple ? 0 : 10 + 30)
                                        + (loopSimpleRow ? 10 + 30 : 0) + loopH + 16));
    r.removeFromTop(12);
    {
        auto c = songPlate.getBounds().reduced(Plate::pad);
        c.removeFromTop(Plate::headingH);
        auto rowR = c.removeFromTop(36).withSizeKeepingCentre(460, 36);   // same 460 column as the other rows
        const int bw = 52, gap = 8, sw = 72;
        const int nBtn = simple ? 2 : 3;   // 재생 정지 (열기)
        const int titleW = rowR.getWidth() - nBtn * (bw + gap) - (sw + gap);
        auto g = rowR;
        songBox.setBounds(g.removeFromLeft(titleW).withSizeKeepingCentre(titleW, 34));
        for (auto* b : { &playBtn, &stopBtn, &openBtn }) {
            if (simple && b == &openBtn) continue;
            g.removeFromLeft(gap);
            b->setBounds(g.removeFromLeft(bw));
        }
        g.removeFromLeft(gap);
        songsBtn.setBounds(g.removeFromLeft(sw));
        c.removeFromTop(12);
        auto pr = c.removeFromTop(22).withSizeKeepingCentre(460, 22);
        if (!simple) {
            timeText.setBounds(pr.removeFromRight(96));
            pr.removeFromRight(16);
        }
        progress.setBounds(pr.withSizeKeepingCentre(pr.getWidth(), 10));
        c.removeFromTop(10);
        {   // 키 조절: label | [−] value [+] | resulting key (same 72 + 12 start as the other rows)
            auto kr = c.removeFromTop(30).withSizeKeepingCentre(460, 30);
            shiftL.setBounds(kr.removeFromLeft(72));
            kr.removeFromLeft(12);
            shift.layout(kr, 28);
            kr.removeFromLeft(16);
            shiftStatus.setBounds(kr);
        }
        if (showHarmonyTrack) {   // the song's harmony track volume (the MR volume is in 소리 크기)
            c.removeFromTop(10);
            auto hr = c.removeFromTop(30).withSizeKeepingCentre(460, 30);
            hVolLabel.setBounds(hr.removeFromLeft(72));
            hr.removeFromLeft(12);
            if (simple) {   // no meter and no value: to the right edge, like the progress bar and 리버브
                hVol.setBounds(hr);
            } else {
                hr.removeFromRight(96 + 12);   // same columns as the level rows
                hVolValue.setBounds(hr.removeFromRight(56));
                hVol.setBounds(hr.withTrimmedRight(8));
            }
        }
        c.removeFromTop(10);
        {   // recording row: label | button | status (saved folder) | 폴더 열기
            auto rr = c.removeFromTop(30).withSizeKeepingCentre(460, 30);
            recL.setBounds(rr.removeFromLeft(72));
            rr.removeFromLeft(12);
            recBtn.setBounds(rr.removeFromLeft(88).withSizeKeepingCentre(88, 26));
            rr.removeFromLeft(16);
            if (recOpenShown) {
                recOpen.setBounds(rr.removeFromRight(88).withSizeKeepingCentre(88, 28));
                rr.removeFromRight(10);
            }
            recStatus.setBounds(rr);
        }
        if (!simple) {
            c.removeFromTop(10);
            loopFold.setBounds(c.removeFromTop(30).withSizeKeepingCentre(460, 30));
        }
        if (loopSimpleRow) {   // 심플: "다른 프로그램 소리 · Google Chrome" | [끄기]
            c.removeFromTop(10);
            auto lr = c.removeFromTop(30).withSizeKeepingCentre(460, 30);
            loopOffBtn.setBounds(lr.removeFromRight(88).withSizeKeepingCentre(88, 28));
            lr.removeFromRight(10);
            loopSimpleL.setBounds(lr);
        }
        if (!simple && loopFold.isOpen()) {
            auto grid = c.withSizeKeepingCentre(460, c.getHeight());
            auto next = [&grid]() { grid.removeFromTop(10); return grid.removeFromTop(30); };
            auto a = next();
            loopAppL.setBounds(a.removeFromLeft(72));
            loopRefresh.setBounds(a.removeFromRight(88));
            a.removeFromRight(10);
            loopApp.setBounds(a.withTrimmedLeft(12).withSizeKeepingCentre(a.getWidth() - 12, 30));
            auto b = next();
            loopVolL.setBounds(b.removeFromLeft(72));
            loopVolValue.setBounds(b.removeFromRight(64));
            loopVol.setBounds(b.reduced(12, 0));
            auto d = next();
            loopSyncL.setBounds(d.removeFromLeft(72));
            loopSyncValue.setBounds(d.removeFromRight(64));
            loopSync.setBounds(d.reduced(12, 0));
            auto e = next();
            loopTalkL.setBounds(e.removeFromLeft(72));
            e.removeFromLeft(12);
            loopTalk.setBounds(e.removeFromLeft(56).withSizeKeepingCentre(56, 26));
            e.removeFromLeft(16);
            loopNote.setBounds(e);
            if (duckRow) duckNote.setBounds(next());
        }
    }

    // ---- plate 3: voice (심플: 바꾸기, 리버브, 화음 and the two buttons)
    const int voiceRows = simple ? 3 : 5;
    voicePlate.setBounds(r.removeFromTop(16 + 26 + voiceRows * 30 + (voiceRows - 1) * 10 + 14 + 36 + 16));
    {
        auto c = voicePlate.getBounds().reduced(Plate::pad);
        c.removeFromTop(Plate::headingH);
        auto grid = c.withSizeKeepingCentre(460, c.getHeight());
        auto next = [&grid]() { auto rr = grid.removeFromTop(30); grid.removeFromTop(10); return rr; };
        auto v = next();   // 바꾸기 | preset list | 조절 (same 72 + 12 start as the other rows)
        changerLabel.setBounds(v.removeFromLeft(72));
        v.removeFromLeft(12);
        voiceAdjBtn.setBounds(v.removeFromRight(88).withSizeKeepingCentre(88, 28));
        v.removeFromRight(10);
        voiceBox.setBounds(v.withSizeKeepingCentre(v.getWidth(), 34));
        if (!simple) {
            auto a = next();
            retuneLabel.setBounds(a.removeFromLeft(72));
            retuneValue.setBounds(a.removeFromRight(64));
            retune.setBounds(a.reduced(12, 0));
            auto b = next();
            keyLabel.setBounds(b.removeFromLeft(72));
            keyScale.setBounds(b.withTrimmedLeft(12).withSizeKeepingCentre(b.getWidth() - 12, 34));
        }
        auto d = next();
        reverbLabel.setBounds(d.removeFromLeft(72));
        if (simple) {   // no value: the slider ends where the 조절 button does
            reverb.setBounds(d.withTrimmedLeft(12));
        } else {
            reverbValue.setBounds(d.removeFromRight(64));
            reverb.setBounds(d.reduced(12, 0));
        }
        auto e = next();
        harmonyLabel.setBounds(e.removeFromLeft(72));
        e.removeFromLeft(12);
        harmony.setBounds(e.removeFromLeft(56).withSizeKeepingCentre(56, 26));
        harmonyBtn.setBounds(e.removeFromRight(88).withSizeKeepingCentre(88, 28));
        grid.removeFromTop(4);
        auto t = grid.removeFromTop(36);   // [오토튠 열기] [목소리 톤] (centred as a pair) and the tone's note
        auto pair = t.withSizeKeepingCentre(140 + 10 + 140, 36);
        tuneBtn.setBounds(pair.removeFromLeft(140));
        pair.removeFromLeft(10);
        toneBtn.setBounds(pair.removeFromLeft(140));
        toneState.setBounds(t.withLeft(toneBtn.getRight() + 10));
    }
}

}  // namespace sm::ui
