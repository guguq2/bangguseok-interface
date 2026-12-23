// HarmonyView.cpp - 화음 설정: harmony on/off with the key it follows, then two voices
// (on/off, interval, level, left-right). The key and scale are the auto-tune's.
#include "ui/Views.h"

namespace sm::ui {

using namespace sm::theme;

static const int kSteps[4] = { 2, 4, -2, 7 };   // 3도 위, 5도 위, 3도 아래, 옥타브 위

static int stepIndex(int degrees)
{
    for (int i = 0; i < 4; ++i)
        if (kSteps[i] == degrees) return i;
    return 0;
}

static juce::String panText(double p)
{
    const int v = juce::roundToInt(p * 100.0);
    if (v == 0) return K("가운데");
    return (v < 0 ? K("왼쪽 ") : K("오른쪽 ")) + juce::String(std::abs(v));
}

HarmonyView::VoiceRows::VoiceRows(const juce::String& heading)
    : plate(heading),
      onL(K("켜기"), 14.0f, false, theme::text, juce::Justification::centredLeft),
      stepL(K("간격"), 14.0f, false, theme::text, juce::Justification::centredLeft),
      volL(K("음량"), 14.0f, false, theme::text, juce::Justification::centredLeft),
      panL(K("좌우"), 14.0f, false, theme::text, juce::Justification::centredLeft),
      step({ { K("3도 위"), {} }, { K("5도 위"), {} }, { K("3도 아래"), {} }, { K("옥타브 위"), {} } }, false),
      volV("", 14.0f, false, theme::text, juce::Justification::centredRight),
      panV("", 14.0f, false, theme::text, juce::Justification::centredRight)
{
    styleSlider(vol);
    vol.setRange(-30.0, 0.0, 0.5);
    vol.setDoubleClickReturnValue(true, -9.0);
    styleSlider(pan);
    pan.setRange(-1.0, 1.0, 0.05);
    pan.setDoubleClickReturnValue(true, 0.0);
}

HarmonyView::HarmonyView(Controller& c) : ctl(c)
{
    addAndMakeVisible(header);
    addAndMakeVisible(top);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &onL, &on, &keyInfo }) addAndMakeVisible(comp);
    on.onChange = [this](bool v) { ctl.settings().harmony = v; ctl.settingsChanged(); };

    for (int i = 0; i < 2; ++i) {
        voices[i] = std::make_unique<VoiceRows>(i == 0 ? K("성부 1") : K("성부 2"));
        auto& v = *voices[i];
        addAndMakeVisible(v.plate);
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &v.onL, &v.stepL, &v.volL, &v.panL, &v.on, &v.step, &v.vol, &v.pan,
                                           &v.volV, &v.panV })
            addAndMakeVisible(comp);
        v.on.onChange = [this](bool) { push(); };
        v.step.onChange = [this](int) { push(); };
        v.vol.onValueChange = [this] { push(); };
        v.pan.onValueChange = [this] { push(); };
    }
    pull();
    applyViewMode();
    ctl.addChangeListener(this);
}

HarmonyView::~HarmonyView() { ctl.removeChangeListener(this); }

void HarmonyView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (simple != simpleView(ctl)) applyViewMode();
    pull();
}

void HarmonyView::applyViewMode()
{
    simple = simpleView(ctl);
    keyInfo.setVisible(!simple || keyWarn);
    for (auto& v : voices)
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &v->panL, &v->pan, &v->volV, &v->panV }) comp->setVisible(!simple);
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
    repaint();
}

void HarmonyView::pull()
{
    const auto& s = ctl.settings();
    on.setOn(s.harmony);
    keyWarn = s.tune.scale == singdsp::Scale::Chromatic;
    if (keyWarn) {
        keyInfo.setText(K("키와 스케일을 정해야 화음이 맞습니다"));
        keyInfo.setColour(juce::Colour(0xffe0b050));
    } else {
        keyInfo.setText(K("키 ") + keyScaleName(s.tune.key, s.tune.scale) + K(" (오토튠과 같이)"));
        keyInfo.setColour(sub);
    }
    keyInfo.setVisible(!simple || keyWarn);   // 심플: only the warning
    for (int i = 0; i < 2; ++i) {
        const auto& hv = s.harmonyVoices[(size_t) i];
        auto& v = *voices[i];
        v.on.setOn(hv.enabled);
        v.step.setSelected(stepIndex(hv.degrees));
        v.vol.setValue(hv.levelDb, juce::dontSendNotification);
        v.pan.setValue(hv.pan, juce::dontSendNotification);
        v.volV.setText(juce::String(hv.levelDb, 1) + " dB");
        v.panV.setText(panText(hv.pan));
        v.vol.setTooltip(v.volL.text() + " " + v.volV.text());   // 심플 hides the values
        v.pan.setTooltip(v.panL.text() + " " + v.panV.text());
        const bool en = hv.enabled;
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &v.step, &v.vol, &v.pan }) comp->setEnabled(en);
    }
}

void HarmonyView::push()
{
    auto& s = ctl.settings();
    for (int i = 0; i < 2; ++i) {
        auto& hv = s.harmonyVoices[(size_t) i];
        auto& v = *voices[i];
        hv.enabled = v.on.isOn();
        hv.degrees = kSteps[juce::jlimit(0, 3, v.step.selected())];
        hv.levelDb = (float) v.vol.getValue();
        hv.pan = (float) v.pan.getValue();
    }
    ctl.settingsChanged();   // broadcasts -> pull() refreshes the value texts
}

void HarmonyView::paint(juce::Graphics& g) { g.fillAll(panel); }

void HarmonyView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);

    top.setBounds(r.removeFromTop(kTopH));
    r.removeFromTop(12);
    {
        auto c = top.getBounds().reduced(Plate::pad).withSizeKeepingCentre(460, 30);
        onL.setBounds(c.removeFromLeft(72));
        c.removeFromLeft(12);
        on.setBounds(c.removeFromLeft(56).withSizeKeepingCentre(56, 26));
        c.removeFromLeft(16);
        keyInfo.setBounds(c);
    }
    for (int i = 0; i < 2; ++i) {
        auto& v = *voices[i];
        v.plate.setBounds(r.removeFromTop(voiceH()));
        r.removeFromTop(12);
        auto c = v.plate.getBounds().reduced(Plate::pad);
        c.removeFromTop(Plate::headingH);
        auto grid = c.withSizeKeepingCentre(460, c.getHeight());
        auto next = [&grid]() { auto rr = grid.removeFromTop(30); grid.removeFromTop(10); return rr; };
        auto a = next();
        v.onL.setBounds(a.removeFromLeft(72));
        a.removeFromLeft(12);
        v.on.setBounds(a.removeFromLeft(56).withSizeKeepingCentre(56, 26));
        auto b = next();
        v.stepL.setBounds(b.removeFromLeft(72));
        b.removeFromLeft(12);
        v.step.setBounds(b.withSizeKeepingCentre(b.getWidth(), 30));
        auto d = next();
        v.volL.setBounds(d.removeFromLeft(72));
        if (simple) {   // no value: the slider runs to the right edge, like the 간격 switch above it
            v.vol.setBounds(d.withTrimmedLeft(12));
            continue;
        }
        v.volV.setBounds(d.removeFromRight(64));
        v.vol.setBounds(d.reduced(12, 0));
        auto e = next();
        v.panL.setBounds(e.removeFromLeft(72));
        v.panV.setBounds(e.removeFromRight(64));
        v.pan.setBounds(e.reduced(12, 0));
    }
}

}  // namespace sm::ui
