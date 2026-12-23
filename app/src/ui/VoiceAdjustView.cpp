// VoiceAdjustView.cpp - 목소리 조절: 높이 (semitones on top of the preset) and 굵기 (throat ratio to the preset) for the
// chosen voice changer preset, kept per preset; 내 목소리 낮은 편 / 높은 편 picks which of the
// table's values are used; 처음 값으로 drops the adjustment of this preset.
#include "ui/Views.h"

#include "core/VoicePresets.h"

namespace sm::ui {

using namespace sm::theme;

static juce::String pitchText(int st)
{
    if (st == 0) return K("기본");
    return (st > 0 ? "+" : "") + juce::String(st) + K(" 반음");
}

// 굵기: the slider is log2 of the ratio to the preset's own throat (-1 ... +1 = x0.5 ... x2), the
// centre is the preset itself ("기본"), left 가늘게, right 굵게; it catches at the centre
static constexpr double kThroatSnap = 0.06;   // about +-4 %
static juce::String throatText(double sliderPos)
{
    const int pct = juce::roundToInt((std::pow(2.0, sliderPos) - 1.0) * 100.0);
    if (pct == 0) return K("기본");
    return (pct > 0 ? K("굵게 ") : K("가늘게 ")) + juce::String(std::abs(pct)) + "%";
}

VoiceAdjustView::VoiceAdjustView(Controller& c) : ctl(c)
{
    addAndMakeVisible(header);
    addAndMakeVisible(plate);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &pitchL, &throatL, &mineL, &pitch, &throat, &pitchV, &throatV, &mine,
                                       &resetBtn })
        addAndMakeVisible(comp);
    styleSlider(pitch);
    pitch.setRange(-12.0, 12.0, 1.0);
    pitch.setDoubleClickReturnValue(true, 0.0);
    pitch.onValueChange = [this] { push(); };
    styleSlider(throat);
    throat.setRange(-1.0, 1.0, 0.01);
    throat.setDoubleClickReturnValue(true, 0.0);
    throat.onValueChange = [this] {
        if (const double v = throat.getValue(); v != 0.0 && std::abs(v) < kThroatSnap) {
            throat.setValue(0.0, juce::dontSendNotification);   // catch at "기본"
        }
        push();
    };
    mine.onChange = [this](int i) {
        ctl.settings().voiceHigh = i == 1;
        ctl.settingsChanged();
    };
    resetBtn.getProperties().set("fontPx", 13.0);
    resetBtn.getProperties().set("radius", 6.0);
    resetBtn.onClick = [this] {
        auto& s = ctl.settings();
        s.voiceAdjust.erase(s.voicePreset);
        ctl.settingsChanged();
    };
    pull();
    applyViewMode();
    ctl.addChangeListener(this);
}

VoiceAdjustView::~VoiceAdjustView() { ctl.removeChangeListener(this); }

void VoiceAdjustView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (simple != simpleView(ctl)) applyViewMode();
    pull();
}

void VoiceAdjustView::applyViewMode()
{
    simple = simpleView(ctl);
    pitchV.setVisible(!simple);
    throatV.setVisible(!simple);
    // 심플: no value texts, so a thin tick marks the default (the middle) and the fill starts there
    for (auto* sl : { &pitch, &throat }) {
        sl->getProperties().set("bipolar", simple);
        sl->repaint();
    }
    resized();
    repaint();
}

void VoiceAdjustView::pull()
{
    const juce::ScopedValueSetter<bool> guard(pulling, true);
    const auto& s = ctl.settings();
    const auto& p = voicePresets()[(size_t) voicePresetIndex(s.voicePreset)];
    const bool on = p.table != nullptr;
    plate.setHeading(p.name());
    const auto adj = s.voiceAdjustFor(p.id);
    const double pos = std::log2((double) juce::jlimit(0.5f, 2.0f, adj.throatScale));
    pitch.setValue(adj.pitch, juce::dontSendNotification);
    throat.setValue(pos, juce::dontSendNotification);
    pitchV.setText(pitchText(adj.pitch));
    throatV.setText(throatText(throat.getValue()));
    pitch.setTooltip(pitchL.text() + " " + pitchV.text());
    throat.setTooltip(throatL.text() + " " + throatV.text());
    mine.setSelected(s.voiceHigh ? 1 : 0);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &pitch, &throat, &mine }) comp->setEnabled(on);
    resetBtn.setEnabled(on && !adj.isDefault());
}

void VoiceAdjustView::push()
{
    if (pulling) return;
    auto& s = ctl.settings();
    const auto& p = voicePresets()[(size_t) voicePresetIndex(s.voicePreset)];
    if (p.table == nullptr) return;
    VoiceAdjust a;
    a.pitch = juce::roundToInt(pitch.getValue());
    const double pos = throat.getValue();
    a.throatScale = pos == 0.0 ? 1.0f : (float) std::pow(2.0, pos);   // centre = the preset's own (not adjusted)
    throatV.setText(throatText(pos));
    if (a.isDefault()) s.voiceAdjust.erase(p.id);
    else s.voiceAdjust[p.id] = a;
    ctl.settingsChanged();   // broadcasts -> pull() refreshes the value texts
}

void VoiceAdjustView::paint(juce::Graphics& g) { g.fillAll(panel); }

void VoiceAdjustView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);
    plate.setBounds(r.removeFromTop(kPlateH));
    auto c = plate.getBounds().reduced(Plate::pad);
    c.removeFromTop(Plate::headingH);
    auto grid = c.withSizeKeepingCentre(460, c.getHeight());
    auto next = [&grid]() { auto rr = grid.removeFromTop(30); grid.removeFromTop(10); return rr; };
    auto a = next();
    pitchL.setBounds(a.removeFromLeft(72));
    if (!simple) pitchV.setBounds(a.removeFromRight(80));   // fits "가늘게 50%" / "+12 반음"
    pitch.setBounds(simple ? a.withTrimmedLeft(12) : a.reduced(12, 0));   // 심플: to the right edge, like 내 목소리
    auto b = next();
    throatL.setBounds(b.removeFromLeft(72));
    if (!simple) throatV.setBounds(b.removeFromRight(80));
    throat.setBounds(simple ? b.withTrimmedLeft(12) : b.reduced(12, 0));
    auto d = grid.removeFromTop(30);
    mineL.setBounds(d.removeFromLeft(72));
    d.removeFromLeft(12);
    mine.setBounds(d.withSizeKeepingCentre(d.getWidth(), 30));
    grid.removeFromTop(14);
    resetBtn.setBounds(grid.removeFromTop(34).withSizeKeepingCentre(120, 34));
}

}  // namespace sm::ui
