// Views.h - window contents. Each view is a plain Component sized by preferredSize().
#pragma once

#include "core/Controller.h"
#include "ui/Widgets.h"

#include <juce_dsp/juce_dsp.h>

namespace sm::ui {

// 심플 / 고급 (settings().advancedView): every window shows fewer controls and no numbers in 심플; only what is
// shown changes, never a setting or the sound. A view calls its applyViewMode() when the setting changed.
inline bool simpleView(const Controller& c) { return !c.settings().advancedView; }

// retune speed (ms, 0 ... 400) <-> slider position (0 = slow/natural, 1 = instant/EFX)
juce::NormalisableRange<double> retuneRange();
void styleSlider(juce::Slider& s, juce::Slider::SliderStyle st = juce::Slider::LinearHorizontal);
void makePrimary(juce::TextButton& b, bool primary = true);

// key + scale as one choice ("C 장조" ... "B 단조", "반음계"), ids 1 ... 25
void fillKeyScaleBox(juce::ComboBox& box);
int keyScaleId(int key, singdsp::Scale scale);
void keyScaleFromId(int id, int& key, singdsp::Scale& scale);
juce::String keyScaleName(int key, singdsp::Scale scale);

// 키 조절 value: "0" / "+2" / "−3"
juce::String keyShiftText(int shift);
// "F 장조 → D# 장조" ("F 장조" without a shift, "" for 반음계: only the files move)
juce::String keyShiftResult(int key, singdsp::Scale scale, int shift);
// the one line next to the stepper (both windows): "키 바꾸는 중", the too-long note, or the resulting key
juce::String keyShiftStatus(const Song& song, bool busy, bool refused);
juce::StringArray keyShiftStatusTexts();   // every text that line can show (tests: it must fit)
constexpr float kKeyStatusPx = 13.0f, kKeyValuePx = 14.0f;

// [−] value [+] for a song's key shift (both windows use the same buttons and value text)
struct KeyStepper {
    juce::TextButton minus { juce::String::fromUTF8("\xe2\x88\x92") }, plus { "+" };
    Text value { "", kKeyValuePx, false, theme::text };
    static constexpr int btnW = 34, valueW = 52, width = btnW + valueW + btnW;
    std::function<void(int delta)> onStep;
    void addTo(juce::Component& parent)
    {
        for (juce::Component* c : std::initializer_list<juce::Component*> { &minus, &value, &plus }) parent.addAndMakeVisible(c);
        value.setInkCentred(true);   // "+1" / "−6" / "0" as far from [−] as from [+]
        minus.onClick = [this] { if (onStep) onStep(-1); };
        plus.onClick = [this] { if (onStep) onStep(+1); };
    }
    // row: the controls take `width` from its left, buttons btnW x h
    void layout(juce::Rectangle<int>& row, int h)
    {
        auto a = row.removeFromLeft(width);
        minus.setBounds(a.removeFromLeft(btnW).withSizeKeepingCentre(btnW, h));
        plus.setBounds(a.removeFromRight(btnW).withSizeKeepingCentre(btnW, h));
        value.setBounds(a);
    }
    void set(int shift, bool enabled)
    {
        value.setText(enabled ? keyShiftText(shift) : juce::String("-"));
        value.setColour(enabled ? theme::text : theme::sub);
        minus.setEnabled(enabled && shift > Song::kMinKeyShift);
        plus.setEnabled(enabled && shift < Song::kMaxKeyShift);
    }
};

// ------------------------------------------------------------------ (가) main window
class MainView : public juce::Component, private juce::Timer, private juce::ChangeListener {
public:
    explicit MainView(Controller& c);
    ~MainView() override;
    static constexpr int kBaseHeight = 988;   // 고급, folded, without the extra rows (harmony track, loop rows)
    // 심플: no level values / hint / latency / send rows (-86), no loop fold (-40), no 리튠 속도 / 키·스케일 rows (-80)
    static constexpr int kSimpleHeight = kBaseHeight - 86 - 40 - 80;
    juce::Point<int> preferredSize() const
    {
        if (simple) return { 620, kSimpleHeight + (showHarmonyTrack ? 40 : 0) + (loopSimpleRow ? 40 : 0) };
        return { 620, kBaseHeight + (showHarmonyTrack ? 40 : 0) + (loopFold.isOpen() ? loopRows() * 40 : 0) };
    }
    void applyViewMode();                      // 심플 / 고급 changed (or first layout)
    bool isSimple() const { return simple; }
    Segmented& viewToggle() { return viewSeg; }   // tests: the header's [심플 | 고급]
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }

    std::function<void()> onOpenTune, onOpenSetup, onOpenSettings, onQuit, onOpenSongs, onOpenHarmony, onOpenVoiceAdjust, onOpenTone,
        onSizeChanged;
    void setDemo(bool on) { demo = on; refresh(); }
    void setDemoMode(Mode m) { demoMode = m; refresh(); }   // snapshots: which mode the demo shows (default 노래)
    void syncNow() { pullFromSettings(); refresh(); }        // snapshots: settings changed, no message loop
    void setLoopOpen(bool open);
    // snapshots: 0 idle, 1 recording, 2 just stopped, 3 stopped with the longest folder name,
    // 4 stopped by a problem (-1 = real state)
    void setRecordDemo(int state) { recDemo = state; refresh(); }
    juce::Rectangle<int> keyStatusBounds() const { return shiftStatus.getBounds(); }   // tests: the text must fit
    juce::Rectangle<int> keyValueBounds() const { return shift.value.getBounds(); }
    KeyStepper& keyStepper() { return shift; }   // tests: the value's ink against the buttons

private:
    static constexpr int kLoopRows = 4;
    int loopRows() const { return kLoopRows + (duckRow ? 1 : 0); }
    bool duckRow = false;   // one line: Windows may lower the captured sound during a call
    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void refresh();
    void pullFromSettings();
    void chooseFile();
    void fillSongs();
    void fillApps();

    Controller& ctl;
    bool demo = false, simple = true;
    Mode demoMode = Mode::Sing;
    HeaderBar header { K("방구석오인페") };
    juce::TextButton menuBtn { K("메뉴") };
    // [심플 | 고급] next to 메뉴: one switch for every window (saved)
    Segmented viewSeg { { { K("심플"), {} }, { K("고급"), {} } }, false };
    juce::Component headRight;
    juce::SharedResourcePointer<juce::TooltipWindow> tips;   // 심플: the hidden numbers and notes on mouse-over
    void updateTips();

    Plate modePlate, songPlate { K("지금 곡") }, voicePlate { K("목소리") };
    Segmented modeSeg;

    // "소리 크기": name · slider · value · meter per row (마이크 / 목소리 / MR), then the send total
    void refreshLevels();
    Text micL { K("마이크"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        voiceL { K("목소리"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        sendTotalL { K("보내는 소리"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider micGain, voiceVol;
    Text micGainV { "", 14.0f, false, theme::text, juce::Justification::centredRight },
        voiceVolV { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    LevelMeter micMeter, voiceMeter, mrMeter, sendMeter;
    Text levelHint { K("막대 끝이 빨갛게 켜지면 그 줄을 줄이세요"), 13.0f, false, theme::sub, juce::Justification::centredLeft };
    int lastClip[4] { -1, -1, -1, -1 };
    double clipUntil[4] {};
    Text latLabel { K("지연 (측정값)"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    Text latValue { "-", 14.0f, false, theme::text, juce::Justification::centredRight };
    Text sendLabel { K("보내는 곳"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    Text sendValue { "-", 14.0f, false, theme::sub, juce::Justification::centredRight };

    juce::ComboBox songBox;                 // the song list + a file opened on its own
    juce::String songSig;                   // rebuild the list only when it changed
    int songTick = 0;
    juce::TextButton playBtn { K("재생") }, stopBtn { K("정지") }, openBtn { K("열기") }, songsBtn { K("곡 준비") };
    Bar progress;
    Text timeText { "0:00 / 0:00", 13.0f, false, theme::sub, juce::Justification::centredRight };
    Text mrVolLabel { "MR", 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider mrVol;
    Text mrVolValue { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    Text hVolLabel { K("화음 트랙"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider hVol;
    Text hVolValue { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    bool showHarmonyTrack = false;
    // 키 조절 of the current song (saved to the song): label | [−] value [+] | resulting key / "키 바꾸는 중"
    Text shiftL { K("키 조절"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    KeyStepper shift;
    Text shiftStatus { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    void refreshShift();

    // recording: one row (button, status / saved folder, "폴더 열기")
    void refreshRecord();
    int recDemo = -1;
    Text recL { K("녹음"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    RecordButton recBtn;
    Text recStatus { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    juce::TextButton recOpen { K("폴더 열기") };
    bool recOpenShown = false;

    // other program's sound (folded by default)
    FoldRow loopFold { K("다른 프로그램 소리") };
    // 심플: while another program's sound is being sent, one line says so, with [끄기] (off: no line)
    Text loopSimpleL { "", 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::TextButton loopOffBtn { K("끄기") };
    bool loopSimpleRow = false;
    void updateLoopSimpleRow();
    Text loopAppL { K("프로그램"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        loopVolL { K("음량"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        loopSyncL { K("박자 맞춤"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        loopTalkL { K("말할 때도"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::ComboBox loopApp;
    juce::TextButton loopRefresh { K("새로 찾기") };
    juce::Slider loopVol, loopSync;
    Text loopVolValue { "", 14.0f, false, theme::text, juce::Justification::centredRight },
        loopSyncValue { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    Chip loopTalk;
    Text loopNote { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    Text duckNote { K("통화 중엔 작아질 수 있어요 · 소리 설정 > 통신 > 아무 작업 안 함"), 13.0f, false, juce::Colour(0xffe0b050),
                    juce::Justification::centredLeft };
    std::vector<juce::String> appExes;      // combo item id - 2 -> exe

    Text retuneLabel { K("리튠 속도"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider retune;
    Text retuneValue { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    Text keyLabel { K("키·스케일"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::ComboBox keyScale;
    Text reverbLabel { K("리버브"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider reverb;
    Text reverbValue { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    Text harmonyLabel { K("화음"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    Chip harmony;
    juce::TextButton harmonyBtn { K("화음 설정") };
    juce::TextButton tuneBtn { K("오토튠 열기") };
    // voice changer (both modes): preset list + "조절"
    void fillVoiceBox();
    Text changerLabel { K("바꾸기"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::ComboBox voiceBox;
    juce::TextButton voiceAdjBtn { K("조절") };

    // 목소리 톤 (both modes): on/off · 중저음 <-> 하이 handle · 목소리 맞추기 / 처음대로 / 자세히 · status
    void refreshTone();
    // 목소리 톤: a button next to 오토튠 열기 (the tone window) and a short note while the tone is on
    juce::TextButton toneBtn { K("목소리 톤") };
    Text toneState { "", 13.0f, false, theme::accent, juce::Justification::centredLeft };

    std::unique_ptr<juce::FileChooser> chooser;
};

// ------------------------------------------------------------------ (라) auto-tune window
class TuneView : public juce::Component, private juce::Timer, private juce::ChangeListener {
public:
    explicit TuneView(Controller& c);
    ~TuneView() override;
    // 고급: 간단 (620 x 432) or 자세히 (820 x 746); 심플: always 간단 without the English lines, end labels and value pills
    juce::Point<int> preferredSize() const
    {
        return detailed ? juce::Point<int>(820, 746) : juce::Point<int>(620, simple ? 394 : 432);
    }
    void setDetailed(bool d);   // the 간단 / 자세히 switch (shown in 고급 only)
    bool isDetailed() const { return detailed; }
    void applyViewMode();
    std::function<void()> onSizeChanged;
    void setDemo(bool on);
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }

private:
    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void pullFromSettings();
    void pushTune(bool applyScaleToo);
    bool isLastNote(int pitchClass) const;
    void layoutSimple(juce::Rectangle<int> r);
    void layoutDetail(juce::Rectangle<int> r);

    Controller& ctl;
    bool detailed = false, demo = false, userDetailed = false, simple = true;
    HeaderBar header { K("오토튠") };
    juce::SharedResourcePointer<juce::TooltipWindow> tips;
    Segmented viewSeg;

    // shared controls (both views): voice/key/scale
    Plate topPlate, midPlate, lowPlate;
    DualLabel voiceL { K("목소리 종류"), "Input Type" }, keyL { K("키"), "Key" }, scaleL { K("스케일"), "Scale" };
    juce::ComboBox voiceBox, keyBox, scaleBox;
    // detailed top row
    DualLabel transL { K("트랜스포즈"), "Transpose" }, detuneL { K("디튠"), "Detune" }, trackL { K("트래킹"), "Tracking" },
        formantL { K("포먼트·스로트"), "Formant / Throat" };
    juce::Slider transpose, detune, tracking, throat;
    Chip formantChip;   // keep formants on/off; the throat bar next to it (0.5 ... 2.0)

    // simple view
    DualLabel retuneL { K("리튠 속도"), "Retune Speed", juce::Justification::centredLeft },
        humanL { K("휴머나이즈"), "Humanize", juce::Justification::centredLeft };
    juce::Slider retuneS, humanS;
    Pill retuneP, humanP;
    Text endSlow { K("느림 Slow"), 11.0f, false, theme::sub, juce::Justification::centredLeft },
        endFast { K("빠름 Fast"), 11.0f, false, theme::sub }, endEfx { K("효과음 EFX"), 11.0f, false, theme::sub, juce::Justification::centredRight };
    NoteKeys keys;

    // detailed view
    juce::Slider kRetune, kFlex, kHuman, kVib;
    DualLabel kRetuneL { K("리튠 속도"), "Retune Speed" }, kFlexL { K("플렉스 튠"), "Flex-Tune" },
        kHumanL { K("휴머나이즈"), "Humanize" }, kVibL { K("내추럴 비브라토"), "Natural Vibrato" };
    Pill kRetuneP, kFlexP, kHumanP, kVibP;
    TuneRing ring;
    juce::TextButton holdBtn { K("홀드") };
    DualLabel editL { K("건반 편집"), "Keyboard Edit" }, modeL { K("건반 방식"), "Keyboard Mode" };
    Segmented editSeg, keyModeSeg;
    Piano piano;
    bool momentaryRemoved = false;
};

// ------------------------------------------------------------------ (나) song preparation
class SongsView : public juce::Component, private juce::ChangeListener, private juce::Timer {
public:
    explicit SongsView(Controller& c);
    ~SongsView() override;
    juce::Point<int> preferredSize() const { return { 620, 40 + 16 + kPlateH + 16 }; }
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }
    void select(const juce::String& id);   // show this song on the right (saves unsaved edits first)
    juce::Rectangle<int> keyStatusBounds() const { return shiftResult.getBounds(); }   // tests: the text must fit
    juce::Rectangle<int> keyValueBounds() const { return shift.value.getBounds(); }
    KeyStepper& keyStepper() { return shift; }   // tests: the value's ink against the buttons

private:
    static constexpr int kPlateH = 16 + 26 + 4 * 34 + 3 * 10 + 16 + 34 + 16;
    void refreshShift();
    struct SongList : public juce::Component {
        std::vector<Song> rows;
        juce::String selected, current;   // shown entry / the song in use
        std::function<void(const juce::String&)> onSelect;
        static constexpr int rowH = 40, gap = 6;
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent& e) override;
    };
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void reloadList();
    void showDraft();
    void commit();
    void chooseFile(bool harmonyTrack);
    void addSong();

    Controller& ctl;
    HeaderBar header { K("곡 준비") };
    juce::SharedResourcePointer<juce::TooltipWindow> tips;
    SongList list;
    juce::Viewport listView;
    juce::TextButton addBtn { K("곡 추가") };
    Plate plate;
    Text mrL { "MR", 14.0f, false, theme::text, juce::Justification::centredLeft },
        hL { K("화음"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        keyL { K("키"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        shiftL { K("키 조절"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    KeyStepper shift;   // saved at once (not part of the draft): the song is heard in the new key
    Text shiftResult { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    FieldBox mrBox, hBox;
    juce::ComboBox keyBox;
    juce::TextButton mrBtn { K("바꾸기") }, hBtn { K("바꾸기") }, hClear { K("빼기") }, saveBtn { K("저장") },
        useBtn { K("지금 곡으로") }, delBtn { K("삭제") };
    Song draft;
    bool hasDraft = false, dirty = false;
    int deleteArmed = 0;   // ticks left on "click again to delete"
    std::unique_ptr<juce::FileChooser> chooser;
};

// ------------------------------------------------------------------ harmony settings (from the main window)
class HarmonyView : public juce::Component, private juce::ChangeListener {
public:
    explicit HarmonyView(Controller& c);
    ~HarmonyView() override;
    // 심플: no 좌우 row, no values, the key line only for its warning
    juce::Point<int> preferredSize() const { return { 620, 40 + 16 + kTopH + 12 + 2 * voiceH() + 12 + 16 }; }
    void applyViewMode();
    std::function<void()> onSizeChanged;
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }

private:
    static constexpr int kTopH = 16 + 30 + 16;
    static constexpr int kVoiceH = 16 + 26 + 4 * 30 + 3 * 10 + 16;
    static constexpr int kSimpleVoiceH = 16 + 26 + 3 * 30 + 2 * 10 + 16;
    int voiceH() const { return simple ? kSimpleVoiceH : kVoiceH; }
    bool simple = true, keyWarn = false;
    juce::SharedResourcePointer<juce::TooltipWindow> tips;
    struct VoiceRows {
        Plate plate;
        Text onL, stepL, volL, panL;
        Chip on;
        Segmented step;
        juce::Slider vol, pan;
        Text volV, panV;
        VoiceRows(const juce::String& heading);
    };
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void pull();
    void push();

    Controller& ctl;
    HeaderBar header { K("화음 설정") };
    Plate top;
    Text onL { K("화음"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    Chip on;
    Text keyInfo { "", 13.0f, false, theme::sub, juce::Justification::centredRight };
    std::unique_ptr<VoiceRows> voices[2];
};

// ------------------------------------------------------------------ voice changer "조절" (from the main window)
// 높이 / 굵기 for the chosen preset (kept per preset), 내 목소리 낮은 편 / 높은 편 (which table values), 처음 값으로
class VoiceAdjustView : public juce::Component, private juce::ChangeListener {
public:
    explicit VoiceAdjustView(Controller& c);
    ~VoiceAdjustView() override;
    static constexpr int kPlateH = 16 + 26 + 3 * 30 + 2 * 10 + 14 + 34 + 16;
    juce::Point<int> preferredSize() const { return { 524, 40 + 16 + kPlateH + 16 }; }
    void applyViewMode();   // 심플: no value texts (in the sliders' tooltips)
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void pull();
    void push();

    Controller& ctl;
    bool pulling = false, simple = true;
    HeaderBar header { K("목소리 조절") };
    juce::SharedResourcePointer<juce::TooltipWindow> tips;
    Plate plate;
    Text pitchL { K("높이"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        throatL { K("굵기"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        mineL { K("내 목소리"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider pitch, throat;
    Text pitchV { "", 14.0f, false, theme::text, juce::Justification::centredRight },
        throatV { "", 14.0f, false, theme::text, juce::Justification::centredRight };
    Segmented mine { { { K("낮은 편"), {} }, { K("높은 편"), {} } }, false };
    juce::TextButton resetBtn { K("처음 값으로") };
};

// ------------------------------------------------------------------ 목소리 톤 자세히
// value box (drag left/right to change, click to type a number, double-click for the default)
class ValueBox : public juce::Slider, private juce::Timer {
public:
    ValueBox();
    ~ValueBox() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    bool editing() const { return editor != nullptr; }
    void showEditor();

private:
    void timerCallback() override;
    void closeEditor(bool commit);
    std::unique_ptr<juce::TextEditor> editor;
    juce::Point<int> downAt;
    bool moved = false;
};

// response curve, the voice's spectrum before / after the EQ, draggable band points
class ToneGraph : public juce::Component {
public:
    explicit ToneGraph(Controller& c) : ctl(c) {}
    static constexpr int kPoints = 200;                   // display points, 20 Hz ... 20 kHz (log)
    static double pointHz(int i) { return 20.0 * std::pow(1000.0, i / (double) (kPoints - 1)); }
    void setSpectra(const std::vector<float>& preDb, const std::vector<float>& postDb, bool have);
    std::function<void()> onEdit;   // settings().tone changed
    int selectedBand() const { return selected; }
    void paint(juce::Graphics& g) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent&) override { hover = -1; repaint(); }
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent&) override { dragging = false; }
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override;

    juce::Rectangle<float> plot() const;
    float xOf(double hz) const;
    double hzOf(float x) const;
    float yOf(double db) const;     // EQ scale, -15 ... +15 dB
    float specY(double dbfs) const; // spectrum scale, 0 ... -90 dBFS (its own axis on the right)
    double dbOf(float y) const;
    juce::Point<float> bandPoint(int band) const;

private:
    int hit(juce::Point<float> p) const;
    Controller& ctl;
    std::vector<float> pre, post;
    bool haveSpectra = false;
    int selected = -1, hover = -1;
    bool dragging = false;
};

class ToneView : public juce::Component, private juce::Timer, private juce::ChangeListener {
public:
    explicit ToneView(Controller& c);
    ~ToneView() override;
    static constexpr int kGraphH = 260, kTableH = 26 + 8 + 28 + 8 + 28 + 8 + 28, kIconW = 18, kChipW = 46;
    static constexpr int kPlateH = 16 + 30 + 12 + kGraphH + 12 + kTableH + 16;
    // the simple part (handle, 목소리 맞추기, 처음대로, status, the 자세히 fold) and, opened, the six bands
    static constexpr int kSimpleH = 16 + 30 + 10 + 34 + 10 + 30 + 10 + 30 + 16;
    // 심플 (the view mode): the handle and the two buttons; the status line only while 목소리 맞추기 has
    // something to say (listening, a problem, a result to undo); no 자세히
    static constexpr int kPlainH = 16 + 30 + 10 + 34 + 16, kStatusRowH = 10 + 30;
    int simplePlateH() const { return simple ? kPlainH + (statusRow ? kStatusRowH : 0) : kSimpleH; }
    juce::Point<int> preferredSize() const
    {
        return detailShown() ? juce::Point<int>(920, 40 + 16 + kSimpleH + 12 + kPlateH + 16)
                             : juce::Point<int>(620, 40 + 16 + simplePlateH() + 16);
    }
    void setOpen(bool o);   // 자세히 open / folded (고급 only shows it)
    bool isOpen() const { return open; }
    bool detailShown() const { return open && !simple; }
    void applyViewMode();
    std::function<void()> onSizeChanged;
    void syncNow();         // snapshots: settings / match state changed, no message loop
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;   // the band shape icons, the border
    void setDemo(bool on);   // snapshots: a made-up spectrum (no sound is running)
    ToneGraph& graph() { return graphView; }

private:
    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void pull();
    void refreshSimple();
    void analyse();

    Controller& ctl;
    bool demo = false, pulling = false, live = true, open = false, listening = false, undoShown = false;
    bool simple = true, statusRow = true;
    HeaderBar header { K("목소리 톤") };
    juce::SharedResourcePointer<juce::TooltipWindow> tips;
    Plate simplePlate, plate;
    // the whole tone on / off: "톤 [켜짐]" in the header row
    juce::Component headSwitch;
    Text headL { K("톤"), 14.0f, false, theme::text, juce::Justification::centredRight };
    Chip toneOn;
    Text tiltL { K("중저음 \xe2\x86\x94 하이"), 14.0f, false, theme::text, juce::Justification::centredLeft };   // left = 중저음, right = 하이
    juce::Slider tilt;   // bipolar: 0 in the middle
    Text tiltV { "", 13.0f, false, theme::sub, juce::Justification::centredRight };   // "0", "하이 +4", "중저음 +6"
    juce::TextButton matchBtn { K("목소리 맞추기") }, resetBtn { K("처음대로") }, undoBtn { K("되돌리기") };
    Text status { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    Bar progress;
    FoldRow more { K("자세히") };
    juce::TextButton compareBtn { K("원래 소리 듣기") };
    Text levelL { K("크기 맞춤"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    Chip levelOn;
    Text levelV { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    ToneGraph graphView;
    struct Column {
        Text name;
        Chip on;
        ValueBox freq, gain, q;
    };
    std::array<Column, singdsp::ToneParams::kBands> cols;
    Segmented slope { { { "12", "dB/oct" }, { "24", "dB/oct" } }, false };   // low cut slope
    // spectrum analysis (message thread): the scope tap's last samples
    std::vector<float> ringPre, ringPost, tmp[2], specPre, specPost;
    std::vector<float> fftBuf, window;
    int ringPos = 0, fresh = 0;
    bool haveSpec = false;
    std::unique_ptr<juce::dsp::FFT> fft;
};

// ------------------------------------------------------------------ (다) first-run setup
class SetupView : public juce::Component, private juce::Timer, private juce::ChangeListener {
public:
    explicit SetupView(Controller& c);
    ~SetupView() override;
    juce::Point<int> preferredSize() const { return { 620, 576 }; }
    void setStep(int s);
    // --snapshot only: draw the "no virtual cable" state on a PC that has one
    void setDemoNoCable(bool on) { demoNoCable = on; refresh(); resized(); }
    std::function<void()> onFinish;
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }

private:
    bool hasCable() const { return !demoNoCable && ctl.cableInstalled(); }
    bool demoNoCable = false;
    struct StepRow : public juce::Component {
        int number = 1;
        juce::String title, note;
        bool current = false, done = false;
        void paint(juce::Graphics& g) override;
    };
    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void refresh();
    void action();

    Controller& ctl;
    int step = 0;
    bool done[4] {};
    HeaderBar header { K("처음 설정") };
    StepRow rows[4];
    juce::TextButton rowBtn;
    Badge rowBadges[4];
    Plate detail;
    // step 1
    juce::ComboBox micBox;
    Bar micBar;
    // shared detail text
    Text detailTitle { "", 15.0f, true }, detailNote { "", 13.0f, false, theme::sub };
    juce::Label guide;
    // step 2 without a cable: where to get VB-Cable (opens the browser, nothing is downloaded by us)
    juce::HyperlinkButton cableLink { K("VB-Cable 받는 곳 열기 (vb-audio.com/Cable)"), juce::URL("https://vb-audio.com/Cable/") };
    juce::TextButton measureBtn { K("측정") };
    juce::TextButton prevBtn { K("이전") }, nextBtn { K("다음") };
};

// ------------------------------------------------------------------ settings
class SettingsView : public juce::Component, private juce::ChangeListener, private juce::Timer {
public:
    explicit SettingsView(Controller& c, std::function<juce::String()> applyHotkeys);
    ~SettingsView() override;
    juce::Point<int> preferredSize() const
    {
        if (simple) return { 620, HeaderBar::height + 16 + simpleDevH() + 12 + simpleKeyH() + 12 + simpleRecH() + 16 };
        return { 620, HeaderBar::height + 16 + kDevPlateH + 12 + kSoundPlateH + 12 + kKeyPlateH + 12 + kRecPlateH + 16 };
    }
    // 심플: 소리 길 = microphone, a device row per bus (with its mute), the on / off grid and one volume per bus;
    // the warning line only when there is one. No 잡음 plate, no 측정 입력 / 버퍼 / status / meters / dB cells.
    // 단축키 without the note (a problem still shows); 녹음 = the folder row only.
    int simpleDevH() const
    {
        return 16 + 26 + 34 + 10 + 3 * 30 + 2 * 8 + 14 + 20 + 4 + kRows * 30 + (kRows - 1) * 8 + 8 + 30 + (gateRow ? 8 + 18 : 0)
               + (warnRow ? 8 + 18 : 0) + 16;
    }
    int simpleKeyH() const { return 16 + 26 + 3 * (34 + 8) - 8 + (keyNoteRow ? 8 + 20 : 0) + 16; }
    static constexpr int kSimpleRecH = 16 + 26 + 34 + 16;
    int simpleRecH() const { return kSimpleRecH + (stemsRow ? 8 + 18 : 0); }
    void applyViewMode();
    bool isSimple() const { return simple; }
    std::function<void()> onSizeChanged;
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }
    void reload();
    static constexpr int kRecPlateH = 16 + 26 + 34 + 8 + 30 + 16;
    // 소리 길: mic row; "A1·A2 듣기" heading, A1 and A2 rows (label, full-width device, mute, meter below);
    // "B1 보내기" heading, B1 row; the source x bus grid (column heads with master / mute); note, status,
    // 측정 입력, 버퍼
    static constexpr int kBusRowH = 30 + 3 + 6;
    static constexpr int kDevPlateH = 16 + 26 + 34 + 10 + 20 + 4 + kBusRowH + 8 + kBusRowH + 10 + 20 + 4 + kBusRowH + 14
                                      + 20 + 4 + 3 * 30 + 2 * 8 + 8 + 18 + 4 + 26 + 8 + 34 + 8 + 34 + 16;
    static constexpr int kSoundPlateH = 16 + 26 + 30 + 16;
    static constexpr int kKeyPlateH = 16 + 26 + 3 * (34 + 8) + 20 + 16;
    static juce::String sendWarning(const juce::String& sendName);  // "" or a one-line caution
    std::function<void()> onOpenRouting;   // [자세히]: the 소리 길 window
    void setDemo(bool on);                 // snapshots: meters with made-up levels

    // the simple matrix rows (내 목소리 / 반주(MR) / 잡은 소리): the cell value and its text
    static constexpr int kRows = 3;
    static juce::String cellDbText(double db, double minDb);
    // a bus's device list: devices a bus before it has (B1, then A1, A2) are shown dimmed with
    // "B1에서 사용 중" and cannot be picked; nothing is ever taken from another bus
    struct DeviceItem { juce::String name, label; bool enabled = true; };
    static std::vector<DeviceItem> deviceItems(const AppSettings& s, int bus, const juce::StringArray& outs);
    // the grid's column head: "B1 보내기 · −3.0 dB", "A2 듣기 · 음소거"
    static juce::String busHeadText(const AppSettings& s, int bus);

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void fillDevices();
    void applyDevices(int changedBus = -1);
    void fillMatrix();

    Controller& ctl;
    std::function<juce::String()> applyKeys;
    HeaderBar header { K("설정") };
    Plate devPlate { K("소리 길") }, soundPlate { K("잡음") }, keyPlate { K("단축키") };

    // shared WASAPI only; the buffer is whatever Windows gives the device (read-only)
    Text micL { K("마이크"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        capL { K("측정 입력"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        bufL { K("버퍼"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::ComboBox micBox, capBox;
    // A1 · A2 · B1: a row each (label, device over the full width, mute; the meter after the master below)
    Text listenHead { K("A1·A2 듣기 (내 헤드폰·스피커)"), 13.0f, true, theme::text, juce::Justification::centredLeft },
        sendHead { K("B1 보내기 (디스코드·게임·방송으로)"), 13.0f, true, theme::accent, juce::Justification::centredLeft };
    Text busRowL[kRouteBuses] { { "A1", 14.0f, true, theme::text, juce::Justification::centredLeft },
                                { "A2", 14.0f, true, theme::text, juce::Justification::centredLeft },
                                { "B1", 14.0f, true, theme::accent, juce::Justification::centredLeft } };
    juce::ComboBox busBox[kRouteBuses];
    Chip busMuteChip[kRouteBuses];
    LevelMeter busMeter[kRouteBuses];
    juce::StringArray outNames;   // the device list the bus boxes were filled from (item id = index + 1)
    // the grid's column heads, with the bus master / mute
    Text busHead[kRouteBuses] { { route::busName(BusA1), 13.0f, true, theme::text, juce::Justification::centredLeft },
                                { route::busName(BusA2), 13.0f, true, theme::text, juce::Justification::centredLeft },
                                { route::busName(BusB1), 13.0f, true, theme::accent, juce::Justification::centredLeft } };
    juce::SharedResourcePointer<juce::TooltipWindow> tips;   // full device names
    Text rowL[kRows] { { K("내 목소리"), 14.0f, false, theme::text, juce::Justification::centredLeft },
                       { K("반주(MR)"), 14.0f, false, theme::text, juce::Justification::centredLeft },
                       { K("잡은 소리"), 14.0f, false, theme::text, juce::Justification::centredLeft } };
    Chip cellChip[kRows][kRouteBuses];
    ValueBox cellVal[kRows][kRouteBuses];
    juce::TextButton detailBtn { K("자세히") };
    // 심플: one volume per bus (its master) under the grid, no numbers
    Text volL { K("음량"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider busVol[kRouteBuses];
    bool simple = true, warnRow = false, keyNoteRow = false, noteIsWarning = false, gateRow = false, stemsRow = false;
    // 심플: what the hidden 잡음 문턱 and 따로도 저장 are doing, one short line each (changed in 고급)
    Text gateState { "", 13.0f, false, theme::sub, juce::Justification::centredLeft },
        stemsState { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    void updateSimpleRows();   // the warning / key problem lines come and go (심플)
    void layoutSimple();
    Text bufVal { "", 14.0f, false, theme::sub, juce::Justification::centredLeft };
    Text sendNote { "", 13.0f, false, juce::Colour(0xffe0b050), juce::Justification::centredLeft };
    Text devStatus { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    bool demo = false;

    Text gateL { K("잡음 문턱"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::Slider gate;
    Text gateVal { "", 14.0f, false, theme::text, juce::Justification::centredRight };

    Text singL { K("노래 모드"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        talkL { K("말 모드"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        recKeyL { K("녹음"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    juce::ComboBox singMod, singKey, talkMod, talkKey, recMod, recKey;
    Text keyStatus { "", 13.0f, false, theme::sub };
    bool filling = false;

    // recording
    Plate recPlate { K("녹음") };
    Text folderL { K("녹음 폴더"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        stemsL { K("따로도 저장"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        stemsNote { K("목소리 · 생목소리 · 반주를 따로 한 파일씩"), 13.0f, false, theme::sub, juce::Justification::centredLeft };
    FieldBox folderBox;
    juce::TextButton folderChange { K("바꾸기") }, folderOpen { K("열기") };
    Chip stemsChip;
    std::unique_ptr<juce::FileChooser> chooser;
};

// 소리 길 자세히: every cell (the harmony track on its own), bus masters and mutes, meters before /
// after the master with a held peak, and each bus's clock bridge (delay, correction, dropouts)
class RoutingView : public juce::Component, private juce::Timer, private juce::ChangeListener {
public:
    explicit RoutingView(Controller& c);
    ~RoutingView() override;
    static constexpr int kLabelW = 104, kColW = 176, kGap = 10;
    static constexpr int kBusPlateH = 16 + 26 + 20 + 18 + 18 + 18 + 8 + 30 + 8 + 30 + 8 + 12 + 6 + 12 + 6 + 18 + 16;
    static constexpr int kCellPlateH = 16 + 26 + 20 + 6 + kRouteSrcs * 30 + (kRouteSrcs - 1) * 8 + 10 + 30 + 8 + 18 + 16;
    juce::Point<int> preferredSize() const
    {
        return { 16 + Plate::pad + kLabelW + 3 * kColW + 2 * kGap + Plate::pad + 16, HeaderBar::height + 16 + kBusPlateH + 12 + kCellPlateH + 16 };
    }
    void reload();
    void setDemo(bool on);   // snapshots: meters and bridge numbers made up (no sound is running)
    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override { g.setColour(theme::line); g.drawRect(getLocalBounds(), 1); }

private:
    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster*) override { reload(); }
    juce::Rectangle<int> col(juce::Rectangle<int> row, int bus) const;

    Controller& ctl;
    bool demo = false, filling = false;
    HeaderBar header { K("소리 길 자세히") };
    Plate busPlate { K("버스") }, cellPlate { K("소스 \xe2\x86\x92 버스") };
    Text busHead[kRouteBuses] { { route::busName(BusA1), 14.0f, true, theme::text, juce::Justification::centredLeft },
                                { route::busName(BusA2), 14.0f, true, theme::text, juce::Justification::centredLeft },
                                { route::busName(BusB1), 14.0f, true, theme::accent, juce::Justification::centredLeft } };
    Text busDev[kRouteBuses], busInfo[kRouteBuses], busInfo2[kRouteBuses], peak[kRouteBuses];
    Text masterL { K("마스터"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        muteL { K("음소거"), 14.0f, false, theme::text, juce::Justification::centredLeft },
        preL { K("페이더 앞"), 13.0f, false, theme::sub, juce::Justification::centredLeft },
        postL { K("페이더 뒤"), 13.0f, false, theme::sub, juce::Justification::centredLeft },
        peakL { K("피크"), 13.0f, false, theme::sub, juce::Justification::centredLeft };
    ValueBox master[kRouteBuses];
    Chip mute[kRouteBuses];
    LevelMeter pre[kRouteBuses], post[kRouteBuses];
    Text cellHead[kRouteBuses] { { route::busId(BusA1), 13.0f, true, theme::sub, juce::Justification::centredLeft },
                                 { route::busId(BusA2), 13.0f, true, theme::sub, juce::Justification::centredLeft },
                                 { route::busId(BusB1), 13.0f, true, theme::sub, juce::Justification::centredLeft } };
    Text srcL[kRouteSrcs] { { route::srcName(SrcVoice), 14.0f, false, theme::text, juce::Justification::centredLeft },
                            { route::srcName(SrcMr), 14.0f, false, theme::text, juce::Justification::centredLeft },
                            { route::srcName(SrcHarm), 14.0f, false, theme::text, juce::Justification::centredLeft },
                            { route::srcName(SrcProg), 14.0f, false, theme::text, juce::Justification::centredLeft } };
    Chip chip[kRouteSrcs][kRouteBuses];
    ValueBox val[kRouteSrcs][kRouteBuses];
    Text singOnlyL { K("잡은 소리는 노래 때만"), 14.0f, false, theme::text, juce::Justification::centredLeft };
    Chip singOnly;
    Text note { "", 13.0f, false, theme::sub, juce::Justification::centredLeft };
    float hold[kRouteBuses] {};
    double holdUntil[kRouteBuses] {};
    int clipSeen[kRouteBuses] {};
    double clipUntil[kRouteBuses] {};
};

}  // namespace sm::ui
