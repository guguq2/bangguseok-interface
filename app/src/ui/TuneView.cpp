#include "ui/Views.h"

namespace sm::ui {

using namespace sm::theme;

static void setupBar(juce::Slider& s, double lo, double hi, double step, std::function<juce::String(double)> fmt)
{
    styleSlider(s, juce::Slider::LinearBar);
    s.setRange(lo, hi, step);
    s.textFromValueFunction = std::move(fmt);
    s.setMouseDragSensitivity(300);
    s.setVelocityBasedMode(false);
}

TuneView::TuneView(Controller& c)
    : ctl(c),
      viewSeg({ { K("간단"), {} }, { K("자세히"), {} } }, false),
      editSeg({ { K("제외"), "Remove" }, { K("우회"), "Bypass", false } }, false),
      keyModeSeg({ { K("래치"), "Latch" }, { K("모멘터리"), "Momentary" } }, false)
{
    for (auto* p : { &topPlate, &midPlate, &lowPlate }) addChildComponent(p);
    addAndMakeVisible(header);
    viewSeg.setSize(120, 26);
    header.setRight(&viewSeg);
    viewSeg.onChange = [this](int i) { setDetailed(i == 1); };

    // ---- voice / key / scale
    voiceBox.addItem(K("소프라노"), 1);
    voiceBox.addItem(K("알토/테너"), 2);
    voiceBox.addItem(K("낮은 남성"), 3);
    voiceBox.addItem(K("악기"), 4);
    for (int k = 0; k < 12; ++k) keyBox.addItem(noteName(k), k + 1);
    scaleBox.addItem(K("장조"), 1);
    scaleBox.addItem(K("단조"), 2);
    scaleBox.addItem(K("반음계"), 3);
    voiceBox.onChange = [this] {
        ctl.settings().tune.voice = (singdsp::VoiceType) juce::jlimit(0, 3, voiceBox.getSelectedId() - 1);
        pushTune(false);
    };
    keyBox.onChange = [this] {
        ctl.settings().tune.key = juce::jlimit(0, 11, keyBox.getSelectedId() - 1);
        pushTune(true);
    };
    scaleBox.onChange = [this] {
        const int id = scaleBox.getSelectedId();
        ctl.settings().tune.scale = id == 2 ? singdsp::Scale::Minor : (id == 3 ? singdsp::Scale::Chromatic : singdsp::Scale::Major);
        pushTune(true);
    };

    setupBar(transpose, -12, 12, 1, [](double v) { const int i = juce::roundToInt(v); return i > 0 ? "+" + juce::String(i) : juce::String(i); });
    setupBar(detune, 400, 480, 0.1, [](double v) { return juce::String(v, 1) + " Hz"; });
    setupBar(tracking, 0, 100, 1, [](double v) { return juce::String(juce::roundToInt(v)); });
    transpose.setDoubleClickReturnValue(true, 0.0);
    detune.setDoubleClickReturnValue(true, 440.0);
    tracking.setDoubleClickReturnValue(true, 50.0);
    transpose.onValueChange = [this] { ctl.settings().tune.transpose = juce::roundToInt(transpose.getValue()); pushTune(false); };
    detune.onValueChange = [this] { ctl.settings().tune.detuneHz = (float) detune.getValue(); pushTune(false); };
    tracking.onValueChange = [this] { ctl.settings().tune.tracking = (float) tracking.getValue(); pushTune(false); };
    // formant: keep the vocal formants (on) or let them move with the pitch (off);
    // throat: vocal-tract length, only meaningful while formants are kept
    formantChip.onChange = [this](bool on) {
        ctl.settings().tune.formant = on;
        throat.setEnabled(on);
        pushTune(false);
    };
    setupBar(throat, 0.5, 2.0, 0.01, [](double v) { return juce::String(v, 2); });
    throat.setDoubleClickReturnValue(true, 1.0);
    throat.onValueChange = [this] { ctl.settings().tune.throat = (float) throat.getValue(); pushTune(false); };

    // ---- simple view
    for (auto* s : { &retuneS, &humanS }) styleSlider(*s);
    retuneS.setNormalisableRange(retuneRange());
    humanS.setRange(0, 100, 1);
    retuneS.onValueChange = [this] { ctl.settings().tune.retuneSpeed = (float) retuneS.getValue(); pushTune(false); };
    humanS.onValueChange = [this] { ctl.settings().tune.humanize = (float) humanS.getValue(); pushTune(false); };
    keys.onToggle = [this](int pc) {
        auto& n = ctl.settings().tune.noteEnabled[(size_t) pc];
        if (n && isLastNote(pc)) return;  // see isLastNote
        n = !n;
        pushTune(false);
    };

    // ---- detailed view
    for (auto* k : { &kRetune, &kFlex, &kHuman, &kVib }) styleSlider(*k, juce::Slider::RotaryHorizontalVerticalDrag);
    kRetune.setNormalisableRange(retuneRange());
    kFlex.setRange(0, 100, 1);
    kHuman.setRange(0, 100, 1);
    kVib.setRange(-12, 12, 0.1);
    kVib.setDoubleClickReturnValue(true, 0.0);
    kRetune.onValueChange = [this] { ctl.settings().tune.retuneSpeed = (float) kRetune.getValue(); pushTune(false); };
    kFlex.onValueChange = [this] { ctl.settings().tune.flexTune = (float) kFlex.getValue(); pushTune(false); };
    kHuman.onValueChange = [this] { ctl.settings().tune.humanize = (float) kHuman.getValue(); pushTune(false); };
    kVib.onValueChange = [this] { ctl.settings().tune.naturalVibrato = (float) kVib.getValue(); pushTune(false); };

    holdBtn.setClickingTogglesState(true);
    holdBtn.getProperties().set("subText", "Hold");
    editSeg.setSelected(0);
    keyModeSeg.setSelected(0);
    piano.onKey = [this](int pc, bool down) {
        auto& notes = ctl.settings().tune.noteEnabled;
        if (keyModeSeg.selected() == 0) {  // latch: a click toggles the note
            if (down && !(notes[(size_t) pc] && isLastNote(pc))) { notes[(size_t) pc] = !notes[(size_t) pc]; pushTune(false); }
        } else {                           // momentary: removed only while held
            if (down && notes[(size_t) pc] && !isLastNote(pc)) { notes[(size_t) pc] = false; momentaryRemoved = true; pushTune(false); }
            if (!down && momentaryRemoved) { notes[(size_t) pc] = true; momentaryRemoved = false; pushTune(false); }
        }
    };

    for (juce::Component* comp : std::initializer_list<juce::Component*> {
             &voiceL, &keyL, &scaleL, &voiceBox, &keyBox, &scaleBox, &transL, &detuneL, &trackL, &formantL, &transpose,
             &detune, &tracking, &formantChip, &throat, &retuneL, &humanL, &retuneS, &humanS, &retuneP, &humanP, &endSlow, &endFast,
             &endEfx, &keys, &kRetune, &kFlex, &kHuman, &kVib, &kRetuneL, &kFlexL, &kHumanL, &kVibL, &kRetuneP, &kFlexP,
             &kHumanP, &kVibP, &ring, &holdBtn, &editL, &modeL, &editSeg, &keyModeSeg, &piano })
        addChildComponent(comp);

    pullFromSettings();
    applyViewMode();
    ctl.addChangeListener(this);
    startTimerHz(30);
}

TuneView::~TuneView() { ctl.removeChangeListener(this); }

void TuneView::setDemo(bool on)
{
    demo = on;
    if (on) {
        ring.setReading(true, 62, -12.0f);
        piano.setCurrentMidi(62);
        keys.setCurrent(2);
    }
}

void TuneView::setDetailed(bool d)
{
    userDetailed = d;
    applyViewMode();
}

// 심플: the 간단 view only (no 간단 / 자세히 switch), one-line labels, no end labels and no value pills
void TuneView::applyViewMode()
{
    simple = simpleView(ctl);
    detailed = userDetailed && !simple;
    viewSeg.setVisible(!simple);
    viewSeg.setSelected(userDetailed ? 1 : 0);
    const bool s = !detailed;
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &retuneL, &humanL, &retuneS, &humanS, &retuneP, &humanP, &endSlow, &endFast, &endEfx, &keys })
        comp->setVisible(s);
    for (juce::Component* comp : std::initializer_list<juce::Component*> {
             &transL, &detuneL, &trackL, &formantL, &transpose, &detune, &tracking, &formantChip, &throat, &kRetune, &kFlex, &kHuman, &kVib,
             &kRetuneL, &kFlexL, &kHumanL, &kVibL, &kRetuneP, &kFlexP, &kHumanP, &kVibP, &ring, &holdBtn, &editL, &modeL,
             &editSeg, &keyModeSeg, &piano, &lowPlate })
        comp->setVisible(detailed);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &topPlate, &midPlate, &voiceL, &keyL, &scaleL, &voiceBox, &keyBox, &scaleBox })
        comp->setVisible(true);
    voiceL.setVisible(true);
    for (auto* l : { &voiceL, &keyL, &scaleL, &retuneL, &humanL }) l->setShowSmall(!simple);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &endSlow, &endFast, &endEfx, &retuneP, &humanP })
        comp->setVisible(s && !simple);
    resized();
    repaint();
    if (onSizeChanged) onSizeChanged();
}

// The core treats "no note enabled" as "use key + scale", which the keys would not show, so the
// last enabled note cannot be switched off.
bool TuneView::isLastNote(int pc) const
{
    const auto& n = ctl.settings().tune.noteEnabled;
    int on = 0;
    for (bool b : n) on += b ? 1 : 0;
    return on <= 1 && n[(size_t) pc];
}

void TuneView::pushTune(bool applyScaleToo)
{
    if (applyScaleToo) singdsp::applyScale(ctl.settings().tune);
    ctl.settingsChanged();
}

void TuneView::pullFromSettings()
{
    const auto& t = ctl.settings().tune;
    voiceBox.setSelectedId((int) t.voice + 1, juce::dontSendNotification);
    keyBox.setSelectedId(t.key + 1, juce::dontSendNotification);
    scaleBox.setSelectedId(t.scale == singdsp::Scale::Minor ? 2 : (t.scale == singdsp::Scale::Chromatic ? 3 : 1),
                           juce::dontSendNotification);
    transpose.setValue(t.transpose, juce::dontSendNotification);
    detune.setValue(t.detuneHz, juce::dontSendNotification);
    tracking.setValue(t.tracking, juce::dontSendNotification);
    formantChip.setOn(t.formant);
    throat.setValue(t.throat, juce::dontSendNotification);
    throat.setEnabled(t.formant);
    retuneS.setValue(t.retuneSpeed, juce::dontSendNotification);
    humanS.setValue(t.humanize, juce::dontSendNotification);
    kRetune.setValue(t.retuneSpeed, juce::dontSendNotification);
    kFlex.setValue(t.flexTune, juce::dontSendNotification);
    kHuman.setValue(t.humanize, juce::dontSendNotification);
    kVib.setValue(t.naturalVibrato, juce::dontSendNotification);
    retuneP.setText(juce::String(juce::roundToInt(t.retuneSpeed)));
    humanP.setText(juce::String(juce::roundToInt(t.humanize)));
    retuneS.setTooltip(K("리튠 속도 ") + retuneP.shownText() + " ms");   // 심플 hides the pills
    humanS.setTooltip(K("휴머나이즈 ") + humanP.shownText());
    kRetuneP.setText(juce::String(juce::roundToInt(t.retuneSpeed)));
    kFlexP.setText(juce::String(juce::roundToInt(t.flexTune)));
    kHumanP.setText(juce::String(juce::roundToInt(t.humanize)));
    kVibP.setText(juce::String(t.naturalVibrato, 1));
    keys.setEnabledNotes(t.noteEnabled);
    piano.setEnabledNotes(t.noteEnabled);
    transpose.repaint();
    detune.repaint();
    tracking.repaint();
    throat.repaint();
}

void TuneView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (simple != simpleView(ctl)) applyViewMode();
    pullFromSettings();
}

void TuneView::timerCallback()
{
    if (demo || holdBtn.getToggleState()) return;
    const auto m = ctl.engine().tuneMeter();
    // targetMidi / detectedMidi are before transpose (they index noteEnabled, so the keys and the
    // piano light the allowed note); the big ring shows the note that is actually sent out.
    const int midi = m.targetMidi >= 0 ? m.targetMidi : m.detectedMidi;
    const int sent = midi >= 0 ? midi + ctl.settings().tune.transpose : -1;
    ring.setReading(m.voiced && sent >= 0, sent, m.centsOff);
    piano.setCurrentMidi(m.voiced ? midi : -1);
    keys.setCurrent(m.voiced && midi >= 0 ? midi % 12 : -1);
}

void TuneView::paint(juce::Graphics& g) { g.fillAll(panel); }

void TuneView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);
    if (detailed) layoutDetail(r);
    else layoutSimple(r);
}

void TuneView::layoutSimple(juce::Rectangle<int> r)
{
    // plate A: voice / key / scale (심플: one-line labels)
    const int labelH = simple ? 20 : 34;
    topPlate.setBounds(r.removeFromTop(16 + labelH + 6 + 34 + 16));
    r.removeFromTop(12);
    {
        auto c = topPlate.getBounds().reduced(Plate::pad);
        const int gap = 10, w = (c.getWidth() - 2 * gap) / 3;
        DualLabel* labels[3] = { &voiceL, &keyL, &scaleL };
        juce::ComboBox* boxes[3] = { &voiceBox, &keyBox, &scaleBox };
        for (int i = 0; i < 3; ++i) {
            auto cell = c.withX(c.getX() + i * (w + gap)).withWidth(w);
            labels[i]->setBounds(cell.removeFromTop(labelH));
            cell.removeFromTop(6);
            boxes[i]->setBounds(cell.removeFromTop(34));
        }
    }

    // plate B: retune / keys / humanize (심플: no end labels, no pills: the sliders run to the right edge)
    if (simple) {
        midPlate.setBounds(r.removeFromTop(16 + 30 + 18 + NoteKeys::preferredHeight + 14 + 30 + 16));
        auto c = midPlate.getBounds().reduced(Plate::pad);
        auto row = c.removeFromTop(30);
        retuneL.setBounds(row.removeFromLeft(96));
        retuneS.setBounds(row.withTrimmedLeft(12).withSizeKeepingCentre(row.getWidth() - 12, 26));
        c.removeFromTop(18);
        keys.setBounds(c.removeFromTop(NoteKeys::preferredHeight).withSizeKeepingCentre(460, NoteKeys::preferredHeight));
        c.removeFromTop(14);
        auto h = c.removeFromTop(30);
        humanL.setBounds(h.removeFromLeft(96));
        humanS.setBounds(h.withTrimmedLeft(12).withSizeKeepingCentre(h.getWidth() - 12, 26));
        return;
    }
    midPlate.setBounds(r.removeFromTop(16 + 48 + 18 + NoteKeys::preferredHeight + 14 + 36 + 16));
    auto c = midPlate.getBounds().reduced(Plate::pad);
    {
        auto row = c.removeFromTop(48);
        retuneL.setBounds(row.removeFromLeft(96).withHeight(36));
        retuneP.setBounds(row.removeFromRight(52).withHeight(26));
        row.reduce(12, 0);
        retuneS.setBounds(row.withHeight(26));
        auto ends = row.withY(row.getY() + 30).withHeight(16);
        const int third = ends.getWidth() / 3;
        endSlow.setBounds(ends.removeFromLeft(third));
        endEfx.setBounds(ends.removeFromRight(third));
        endFast.setBounds(ends);
    }
    c.removeFromTop(18);
    keys.setBounds(c.removeFromTop(NoteKeys::preferredHeight).withSizeKeepingCentre(460, NoteKeys::preferredHeight));
    c.removeFromTop(14);
    {
        auto row = c.removeFromTop(36);
        humanL.setBounds(row.removeFromLeft(96).withHeight(36));
        humanP.setBounds(row.removeFromRight(52).withHeight(26));
        row.reduce(12, 0);
        humanS.setBounds(row.withHeight(26));
    }
}

void TuneView::layoutDetail(juce::Rectangle<int> r)
{
    // plate A: 7 cells
    topPlate.setBounds(r.removeFromTop(16 + 34 + 6 + 34 + 16));
    r.removeFromTop(12);
    {
        auto c = topPlate.getBounds().reduced(Plate::pad);
        // widths follow content: voice type ("알토/테너") and the formant heading are the longest
        const int gap = 10, n = 7;
        const float weight[7] = { 1.35f, 0.95f, 1.0f, 1.0f, 1.0f, 0.9f, 1.3f };
        const float unit = (float) (c.getWidth() - (n - 1) * gap) / 7.5f;
        juce::Component* labels[7] = { &voiceL, &keyL, &scaleL, &transL, &detuneL, &trackL, &formantL };
        juce::Component* ctrls[6] = { &voiceBox, &keyBox, &scaleBox, &transpose, &detune, &tracking };
        float x = (float) c.getX();
        for (int i = 0; i < n; ++i) {
            const int w = i == n - 1 ? c.getRight() - juce::roundToInt(x) : juce::roundToInt(unit * weight[i]);
            auto cell = c.withX(juce::roundToInt(x)).withWidth(w);
            x += unit * weight[i] + (float) gap;
            labels[i]->setBounds(cell.removeFromTop(34));
            cell.removeFromTop(6);
            auto box = cell.removeFromTop(34);
            if (i < 6) {
                ctrls[i]->setBounds(box);
            } else {   // formant on/off chip + throat bar
                formantChip.setBounds(box.removeFromLeft(52).withSizeKeepingCentre(52, 26));
                box.removeFromLeft(6);
                throat.setBounds(box);
            }
        }
    }

    // plate B: knobs around the pitch ring
    midPlate.setBounds(r.removeFromTop(16 + 308 + 16));
    r.removeFromTop(12);
    {
        auto c = midPlate.getBounds().reduced(Plate::pad);
        const int gap = 12;
        const int unit = (int) ((float) (c.getWidth() - 2 * gap) / 3.5f);
        auto left = c.removeFromLeft(unit);
        c.removeFromLeft(gap);
        auto right = c.removeFromRight(unit);
        c.removeFromRight(gap);
        auto mid = c;

        auto placeKnob = [](juce::Rectangle<int> cell, juce::Slider& k, DualLabel& l, Pill& p) {
            auto a = cell.withSizeKeepingCentre(cell.getWidth(), 76 + 6 + 34 + 6 + 26);
            k.setBounds(a.removeFromTop(76).withSizeKeepingCentre(76, 76));
            a.removeFromTop(6);
            l.setBounds(a.removeFromTop(34));
            a.removeFromTop(6);
            p.setBounds(a.removeFromTop(26).withSizeKeepingCentre(52, 26));
        };
        const int rowH = (left.getHeight() - gap) / 2;
        placeKnob(left.removeFromTop(rowH), kRetune, kRetuneL, kRetuneP);
        placeKnob(left.withTrimmedTop(gap), kFlex, kFlexL, kFlexP);
        placeKnob(right.removeFromTop(rowH), kHuman, kHumanL, kHumanP);
        placeKnob(right.withTrimmedTop(gap), kVib, kVibL, kVibP);

        const int ringSize = juce::jmin(mid.getWidth(), mid.getHeight() - 8 - 36);
        ring.setBounds(mid.removeFromTop(ringSize).withSizeKeepingCentre(ringSize, ringSize));
        mid.removeFromTop(8);
        holdBtn.setBounds(mid.removeFromTop(36).withSizeKeepingCentre(104, 36));
    }

    // plate C: keyboard edit / mode + piano
    lowPlate.setBounds(r.removeFromTop(16 + 68 + 12 + 92 + 16));
    {
        auto c = lowPlate.getBounds().reduced(Plate::pad);
        auto bar = c.removeFromTop(68);
        auto segW = [](const juce::String& k1, const juce::String& e1, const juce::String& k2, const juce::String& e2) {
            const float a = textWidth(k1, font(12.0f, true)) + 5 + textWidth(e1, font(11.0f));
            const float b = textWidth(k2, font(12.0f, true)) + 5 + textWidth(e2, font(11.0f));
            return 2 * (int) std::ceil(juce::jmax(a, b) + 24.0f);
        };
        const int w1 = segW(K("제외"), "Remove", K("우회"), "Bypass");
        const int w2 = segW(K("래치"), "Latch", K("모멘터리"), "Momentary");
        auto g1 = bar.removeFromLeft(juce::jmax(w1, 120));
        auto g2 = bar.removeFromRight(juce::jmax(w2, 120));
        editL.setBounds(g1.removeFromTop(34));
        editSeg.setBounds(g1.withTrimmedTop(6).removeFromTop(28).withSizeKeepingCentre(w1, 28));
        modeL.setBounds(g2.removeFromTop(34));
        keyModeSeg.setBounds(g2.withTrimmedTop(6).removeFromTop(28).withSizeKeepingCentre(w2, 28));
        c.removeFromTop(12);
        piano.setBounds(c.removeFromTop(92));
    }
}

}  // namespace sm::ui
