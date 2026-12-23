// ToneView.cpp - 목소리 톤 자세히: the six bands (로우컷, 저음 셸프, three bells, 공기감 셸프) with frequency, gain
// and Q, the response curve over the voice's spectrum before / after the EQ, compare (원래 소리 듣기) and
// the level match. The same settings as the main window's handle (one EQ for both modes).
#include "ui/Views.h"
#include "core/ToneTilt.h"

namespace sm::ui {

using namespace sm::theme;

namespace {
const char* kBandNames[singdsp::ToneParams::kBands] = { "로우컷", "저음", "중저음", "중음", "또렷함", "공기감" };
const juce::Colour kWarm { 0xffe0b050 };   // the app's warning yellow: "맞추기 전"

double sampleRateOf(Controller& c)
{
    const double r = c.engine().sampleRate();
    return r > 0.0 ? r : 48000.0;
}

juce::String hzText(double hz)
{
    if (hz >= 10000.0) return juce::String(hz / 1000.0, 1) + " kHz";
    if (hz >= 1000.0) return juce::String(hz / 1000.0, 2) + " kHz";
    return juce::String(juce::roundToInt(hz)) + " Hz";
}

juce::String dbText(double db)
{
    const double r = std::round(db * 10.0) / 10.0;
    if (r == 0.0) return "0.0 dB";
    return (r > 0 ? "+" : K("\xe2\x88\x92")) + juce::String(std::abs(r), 1) + " dB";
}

juce::String qText(double q) { return "Q " + juce::String(q, 2); }

// the handle's place: "0", "하이 +4", "중저음 +6.5"
juce::String tiltText(double v)
{
    const double r = std::round(v * 10.0) / 10.0;
    if (r == 0.0) return "0";
    const double a = std::abs(r);
    const auto n = a == std::round(a) ? juce::String((int) a) : juce::String(a, 1);
    return (r > 0 ? K("하이 +") : K("중저음 +")) + n;
}

double roundHz(double hz) { return hz >= 1000.0 ? std::round(hz / 10.0) * 10.0 : std::round(hz); }

double parseNumber(const juce::String& typed)
{
    auto t = typed.trim().toLowerCase().replace(K("\xe2\x88\x92"), "-").replace(",", ".");
    const bool kilo = t.containsChar('k');
    t = t.retainCharacters("0123456789.-+");
    const double v = t.getDoubleValue();
    return kilo ? v * 1000.0 : v;
}

juce::NormalisableRange<double> logRange(double lo, double hi, std::function<double(double)> snap)
{
    return juce::NormalisableRange<double>(
        lo, hi, [](double a, double b, double p) { return a * std::pow(b / a, juce::jlimit(0.0, 1.0, p)); },
        [](double a, double b, double v) { return std::log(juce::jlimit(a, b, v) / a) / std::log(b / a); },
        [snap](double a, double b, double v) { return juce::jlimit(a, b, snap(v)); });
}
}  // namespace

// ------------------------------------------------------------------ ValueBox
ValueBox::ValueBox()
{
    styleSlider(*this, juce::Slider::LinearBar);
    getProperties().set("inkCentre", true);
    setMouseDragSensitivity(300);
    setVelocityBasedMode(false);
}

ValueBox::~ValueBox() { stopTimer(); }

void ValueBox::mouseDown(const juce::MouseEvent& e)
{
    downAt = e.getPosition();
    moved = false;
    juce::Slider::mouseDown(e);
}

void ValueBox::mouseDrag(const juce::MouseEvent& e)
{
    moved = moved || e.getPosition().getDistanceFrom(downAt) > 2;
    juce::Slider::mouseDrag(e);
}

void ValueBox::mouseUp(const juce::MouseEvent& e)
{
    juce::Slider::mouseUp(e);
    moved = moved || e.getPosition().getDistanceFrom(downAt) > 2;
    // a plain click (no drag): type a number, unless a second click follows (double-click = default)
    if (!moved && e.getNumberOfClicks() == 1 && isEnabled()) startTimer(300);
}

void ValueBox::mouseDoubleClick(const juce::MouseEvent& e)
{
    stopTimer();
    juce::Slider::mouseDoubleClick(e);
}

void ValueBox::timerCallback()
{
    stopTimer();
    showEditor();
}

void ValueBox::showEditor()
{
    if (editor != nullptr) return;
    editor = std::make_unique<juce::TextEditor>();
    editor->setFont(font(13.0f));
    editor->setJustification(juce::Justification::centred);
    editor->setText(getTextFromValue(getValue()), false);
    editor->setBounds(getLocalBounds());
    editor->setSelectAllWhenFocused(true);
    editor->onReturnKey = [this] { closeEditor(true); };
    editor->onEscapeKey = [this] { closeEditor(false); };
    editor->onFocusLost = [this] { closeEditor(true); };
    addAndMakeVisible(*editor);
    editor->grabKeyboardFocus();
}

void ValueBox::closeEditor(bool commit)
{
    if (editor == nullptr) return;
    const auto typed = editor->getText();
    // the editor is still inside its own callback: take it away afterwards
    juce::MessageManager::callAsync([sp = juce::Component::SafePointer<ValueBox>(this)] {
        if (sp != nullptr) sp->editor.reset();
    });
    editor->setVisible(false);
    if (commit && typed.trim().isNotEmpty()) setValue(getValueFromText(typed), juce::sendNotificationSync);
}

// ------------------------------------------------------------------ ToneGraph
void ToneGraph::setSpectra(const std::vector<float>& preDb, const std::vector<float>& postDb, bool have)
{
    pre = preDb;
    post = postDb;
    haveSpectra = have;
    repaint();
}

juce::Rectangle<float> ToneGraph::plot() const
{
    return getLocalBounds().toFloat().withTrimmedLeft(34.0f).withTrimmedRight(40.0f).withTrimmedBottom(20.0f);
}

float ToneGraph::xOf(double hz) const
{
    const auto p = plot();
    return p.getX() + p.getWidth() * (float) (std::log(hz / 20.0) / std::log(1000.0));
}

double ToneGraph::hzOf(float x) const
{
    const auto p = plot();
    return 20.0 * std::pow(1000.0, juce::jlimit(0.0, 1.0, (double) ((x - p.getX()) / p.getWidth())));
}

float ToneGraph::yOf(double db) const
{
    const auto p = plot();
    return p.getCentreY() - (float) (db / 15.0) * p.getHeight() * 0.5f;
}

float ToneGraph::specY(double dbfs) const
{
    const auto p = plot();
    return p.getY() + p.getHeight() * (float) juce::jlimit(0.0, 1.0, -dbfs / 90.0);
}

double ToneGraph::dbOf(float y) const
{
    const auto p = plot();
    return -15.0 * (y - p.getCentreY()) / (p.getHeight() * 0.5f);
}

juce::Point<float> ToneGraph::bandPoint(int band) const
{
    const auto t = ctl.appliedTone();   // the handle included: the points sit on the curve
    const auto& b = t.bands[(size_t) band];
    const double db = singdsp::ToneParams::kind(band) == singdsp::ToneBandKind::LowCut ? 0.0 : b.gainDb;
    return { xOf(b.freqHz), yOf(db) };
}

int ToneGraph::hit(juce::Point<float> p) const
{
    int best = -1;
    float bestD = 12.0f;
    for (int b = singdsp::ToneParams::kBands - 1; b >= 0; --b) {
        const float d = bandPoint(b).getDistanceFrom(p);
        if (d <= bestD) { bestD = d; best = b; }
    }
    return best;
}

void ToneGraph::mouseMove(const juce::MouseEvent& e)
{
    const int h = hit(e.position);
    if (h != hover) { hover = h; repaint(); }
    setMouseCursor(h >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
}

void ToneGraph::mouseDown(const juce::MouseEvent& e)
{
    selected = hit(e.position);
    dragging = selected >= 0;
    repaint();
}

void ToneGraph::mouseDrag(const juce::MouseEvent& e)
{
    if (!dragging || selected < 0) return;
    auto& b = ctl.settings().tone.bands[(size_t) selected];
    const bool cut = singdsp::ToneParams::kind(selected) == singdsp::ToneBandKind::LowCut;
    b.on = true;
    b.freqHz = (float) juce::jlimit(20.0, cut ? 300.0 : 20000.0, roundHz(hzOf(e.position.x)));
    if (!cut) {   // the point shows the applied gain; the band keeps its own part (the handle stays added)
        const double shown = std::round(juce::jlimit(-12.0, 12.0, dbOf(e.position.y)) * 10.0) / 10.0;
        b.gainDb = ownGainFor((float) shown, selected, ctl.settings().toneTilt);
    }
    ctl.toneChanged();
    if (onEdit) onEdit();
}

void ToneGraph::mouseDoubleClick(const juce::MouseEvent& e)
{
    const int h = hit(e.position);
    if (h < 0) return;
    auto& b = ctl.settings().tone.bands[(size_t) h];
    b = singdsp::ToneParams::defaultBand(h);
    if (h == 0) ctl.settings().tone.lowCutSlope = 12;
    selected = h;
    ctl.toneChanged();
    if (onEdit) onEdit();
}

void ToneGraph::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    int band = hit(e.position);
    if (band < 0) band = selected;
    const auto kind = singdsp::ToneParams::kind(band);
    if (band < 0 || kind == singdsp::ToneBandKind::LowCut || w.deltaY == 0.0f) return;
    auto& b = ctl.settings().tone.bands[(size_t) band];
    const double hi = kind == singdsp::ToneBandKind::Bell ? 8.0 : 2.0;
    const double q = b.q * std::pow(2.0, (w.deltaY > 0 ? 1.0 : -1.0) / 6.0);
    b.q = (float) (std::round(juce::jlimit(0.3, hi, q) * 100.0) / 100.0);
    selected = band;
    ctl.toneChanged();
    if (onEdit) onEdit();
}

void ToneGraph::paint(juce::Graphics& g)
{
    const auto p = plot();
    const auto t = ctl.appliedTone();
    const double fs = sampleRateOf(ctl);
    fillBox(g, p, 6.0f, bg, line);

    // grid: dB lines, frequency lines and their labels
    const auto small = font(11.0f);
    for (int db : { -12, -6, 0, 6, 12 }) {
        const float y = yOf(db);
        g.setColour(db == 0 ? line.brighter(0.25f) : line.withAlpha(0.7f));
        g.drawHorizontalLine(juce::roundToInt(y), p.getX() + 1.0f, p.getRight() - 1.0f);
        const juce::String s = db == 0 ? juce::String("0") : (db > 0 ? "+" : K("\xe2\x88\x92")) + juce::String(std::abs(db));
        drawText(g, s, { 0.0f, y - 8.0f, 30.0f, 16.0f }, small, sub, juce::Justification::centredRight);
    }
    // units: the EQ (left, dB of boost / cut) and the voice's spectrum (right, dBFS per 1/6 octave)
    drawText(g, "dB", { 0.0f, p.getY(), 30.0f, 16.0f }, small, sub, juce::Justification::centredRight);
    if (haveSpectra) {
        for (int v : { 0, -30, -60, -90 }) {
            const float y = specY(v);
            g.setColour(line.brighter(0.1f));
            g.fillRect(p.getRight(), y - 0.5f, 4.0f, 1.0f);
            const juce::String sv = v == 0 ? juce::String("0") : K("\xe2\x88\x92") + juce::String(-v);
            drawText(g, sv, { p.getRight() + 6.0f, juce::jlimit(p.getY(), p.getBottom() - 16.0f, y - 8.0f), 34.0f, 16.0f }, small, sub,
                     juce::Justification::centredLeft);
        }
        drawText(g, "dBFS", { p.getRight() + 6.0f, p.getBottom() + 2.0f, 34.0f, 16.0f }, small, sub, juce::Justification::centredLeft);
    }
    const std::pair<double, const char*> ticks[] = { { 50, "50" },   { 100, "100" }, { 200, "200" }, { 500, "500" },
                                                     { 1000, "1k" }, { 2000, "2k" }, { 5000, "5k" }, { 10000, "10k" } };
    for (const auto& [hz, label] : ticks) {
        const float x = xOf(hz);
        g.setColour(line.withAlpha(0.7f));
        g.drawVerticalLine(juce::roundToInt(x), p.getY() + 1.0f, p.getBottom() - 1.0f);
        drawText(g, label, { x - 20.0f, p.getBottom() + 2.0f, 40.0f, 16.0f }, small, sub);
    }
    drawText(g, "Hz", { p.getRight() - 24.0f, p.getBottom() + 2.0f, 24.0f, 16.0f }, small, sub, juce::Justification::centredRight);

    juce::Graphics::ScopedSaveState clipState(g);
    g.reduceClipRegion(p.reduced(1.0f).toNearestInt());

    // the voice's spectrum (1/6 octave, dBFS, its own scale on the right): before the EQ filled
    // grey, after it a teal line
    if (haveSpectra && (int) pre.size() == kPoints && (int) post.size() == kPoints) {
        auto ys = [&](float v) { return specY(v); };
        juce::Path fill, a, b;
        fill.startNewSubPath(p.getX(), p.getBottom());
        for (int i = 0; i < kPoints; ++i) {
            const float x = xOf(pointHz(i));
            fill.lineTo(x, ys(pre[(size_t) i]));
            if (i == 0) { a.startNewSubPath(x, ys(pre[0])); b.startNewSubPath(x, ys(post[0])); }
            else { a.lineTo(x, ys(pre[(size_t) i])); b.lineTo(x, ys(post[(size_t) i])); }
        }
        fill.lineTo(p.getRight(), p.getBottom());
        fill.closeSubPath();
        g.setColour(sub.withAlpha(0.14f));
        g.fillPath(fill);
        g.setColour(sub.withAlpha(0.55f));
        g.strokePath(a, juce::PathStrokeType(1.0f));
        g.setColour(accent.withAlpha(0.8f));
        g.strokePath(b, juce::PathStrokeType(1.4f));
    }

    // 목소리 맞추기 result: difference to the target before (yellow) and after (teal), dashed
    const auto& m = ctl.toneMatch();
    if (m.hasResult) {
        const float dash[] = { 5.0f, 4.0f };
        for (int which = 0; which < 2; ++which) {
            juce::Path path;
            bool started = false;
            for (int k = 0; k < singdsp::ToneMatchResult::kThirds; ++k) {
                if (!m.result.used[(size_t) k]) continue;
                const float x = xOf(singdsp::ToneMatcher::thirdOctaveHz(k));
                const float y = yOf(juce::jlimit(-15.0, 15.0, (double) (which == 0 ? m.result.beforeDb[(size_t) k] : m.result.afterDb[(size_t) k])));
                if (!started) { path.startNewSubPath(x, y); started = true; }
                else path.lineTo(x, y);
            }
            juce::Path dashed;
            juce::PathStrokeType(1.6f).createDashedStroke(dashed, path, dash, 2);
            g.setColour(which == 0 ? kWarm : accent);
            g.fillPath(dashed);
        }
    }

    // the EQ's response (what is applied; dimmed while comparing with the original)
    {
        static const std::vector<double> hzs = [] {
            std::vector<double> v(kPoints);
            for (int i = 0; i < kPoints; ++i) v[(size_t) i] = pointHz(i);
            return v;
        }();
        std::vector<double> db(kPoints);
        singdsp::VoiceTone::responseCurveDb(t, hzs.data(), db.data(), kPoints, fs);   // each band designed once
        juce::Path curve;
        for (int i = 0; i < kPoints; ++i) {
            const double hz = hzs[(size_t) i];
            const float x = xOf(hz), y = yOf(juce::jlimit(-16.0, 16.0, db[(size_t) i]));
            if (i == 0) curve.startNewSubPath(x, y);
            else curve.lineTo(x, y);
        }
        g.setColour(t.bypass ? sub.withAlpha(0.6f) : text);
        g.strokePath(curve, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // band points: numbered, filled when on, the selected one in teal
    for (int b = 0; b < singdsp::ToneParams::kBands; ++b) {
        const auto c = bandPoint(b);
        const bool on = t.bands[(size_t) b].on;
        const auto r = juce::Rectangle<float>(18.0f, 18.0f).withCentre(c);
        const bool sel = b == selected || b == hover;
        g.setColour(sel ? accent : (on ? panel2 : bg));
        g.fillEllipse(r);
        g.setColour(on ? accent : sub);
        g.drawEllipse(r.reduced(0.75f), 1.5f);
        drawText(g, juce::String(b + 1), r, font(11.0f, true), sel ? accentInk : (on ? text : sub));
    }

    // legend (top left)
    {
        float x = p.getX() + 10.0f;
        const float y = p.getY() + 6.0f;
        auto item = [&](juce::Colour c, const juce::String& s, bool dashed) {
            g.setColour(c);
            if (dashed) { g.fillRect(x, y + 7.0f, 6.0f, 2.0f); g.fillRect(x + 9.0f, y + 7.0f, 6.0f, 2.0f); }
            else g.fillRect(x, y + 7.0f, 15.0f, 2.0f);
            x += 20.0f;
            drawText(g, s, { x, y, textWidth(s, small) + 2.0f, 16.0f }, small, sub, juce::Justification::centredLeft);
            x += textWidth(s, small) + 14.0f;
        };
        item(text, K("적용 곡선"), false);
        if (haveSpectra) {
            item(sub, K("EQ 전 목소리"), false);
            item(accent, K("EQ 후 목소리"), false);
        }
        if (m.hasResult) {
            item(kWarm, K("맞추기 전"), true);
            item(accent, K("맞춘 뒤 (목표와의 차이)"), true);
        }
    }

    // the hovered / selected band's values next to its point
    const int info = hover >= 0 ? hover : selected;
    if (info >= 0) {
        const auto& b = t.bands[(size_t) info];
        const auto kind = singdsp::ToneParams::kind(info);
        juce::String s = K(kBandNames[info]) + "  " + hzText(b.freqHz);
        if (kind == singdsp::ToneBandKind::LowCut) s << "  " << t.lowCutSlope << " dB/oct";
        else s << "  " << dbText(b.gainDb) << "  " << qText(b.q);
        if (!b.on) s << K("  (꺼짐)");
        const auto f = font(12.0f);
        const float w = textWidth(s, f) + 16.0f;
        const auto c = bandPoint(info);
        auto box = juce::Rectangle<float>(w, 22.0f).withCentre({ c.x, c.y - 26.0f });
        if (box.getY() < p.getY() + 4.0f) box.setY(c.y + 16.0f);
        box.setX(juce::jlimit(p.getX() + 4.0f, p.getRight() - w - 4.0f, box.getX()));
        fillBox(g, box, 5.0f, panel, line);
        drawText(g, s, box, f, text);
    }
}

// ------------------------------------------------------------------ ToneView
ToneView::ToneView(Controller& c) : ctl(c), graphView(c)
{
    addAndMakeVisible(header);
    // the whole tone on / off in the header row: 톤 [켜짐]
    headSwitch.addAndMakeVisible(headL);
    headSwitch.addAndMakeVisible(toneOn);
    headSwitch.setSize(24 + 8 + 56, 26);
    headL.setBounds(0, 0, 24, 26);
    toneOn.setBounds(32, 0, 56, 26);
    header.setRight(&headSwitch);
    // ---- the simple part: 중저음 <-> 하이 handle, 목소리 맞추기, 처음대로, status, 자세히
    addAndMakeVisible(simplePlate);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &tiltL, &tilt, &tiltV, &matchBtn, &resetBtn, &status, &more })
        addAndMakeVisible(comp);
    addChildComponent(undoBtn);
    addChildComponent(progress);
    toneOn.onChange = [this](bool on) { ctl.settings().tone.bypass = !on; ctl.toneChanged(); };
    styleSlider(tilt);
    tilt.setRange(-10.0, 10.0, 0.1);
    tilt.setDoubleClickReturnValue(true, 0.0);
    tilt.getProperties().set("bipolar", true);
    tilt.onValueChange = [this] {
        tiltV.setText(tiltText(tilt.getValue()));
        if (!pulling) ctl.setToneTilt((float) tilt.getValue());
    };
    makePrimary(matchBtn);
    for (auto* b : { &matchBtn, &resetBtn, &undoBtn }) b->getProperties().set("inkCentreX", true);
    for (auto* b : { &resetBtn, &undoBtn }) {
        b->getProperties().set("fontPx", 13.0);
        b->getProperties().set("radius", 6.0);
    }
    matchBtn.onClick = [this] {
        if (ctl.toneMatch().state == ToneMatchStatus::State::Listening) ctl.cancelToneMatch();
        else ctl.startToneMatch();
    };
    resetBtn.onClick = [this] { ctl.resetTone(); };
    undoBtn.onClick = [this] { ctl.undoToneMatch(); };
    more.onToggle = [this](bool o) { setOpen(o); };

    // ---- 자세히: the six bands over the voice's spectrum
    addChildComponent(plate);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &compareBtn, &levelL, &levelOn, &levelV, &graphView, &slope })
        addChildComponent(comp);
    compareBtn.getProperties().set("fontPx", 13.0);
    compareBtn.getProperties().set("radius", 6.0);
    compareBtn.onClick = [this] {
        ctl.settings().tone.bypass = !ctl.settings().tone.bypass;
        ctl.toneChanged();
    };
    levelOn.onChange = [this](bool on) { ctl.settings().tone.autoLevel = on; ctl.toneChanged(); };
    slope.onChange = [this](int i) {
        if (pulling) return;
        ctl.settings().tone.lowCutSlope = i == 1 ? 24 : 12;
        ctl.toneChanged();
    };
    graphView.onEdit = [this] { pull(); };

    for (int b = 0; b < singdsp::ToneParams::kBands; ++b) {
        auto& col = cols[(size_t) b];
        const auto kind = singdsp::ToneParams::kind(b);
        const auto d = singdsp::ToneParams::defaultBand(b);
        col.name.setText(K(kBandNames[b]));
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &col.name, &col.on, &col.freq })
            addChildComponent(comp);
        col.on.onChange = [this, b](bool on) { ctl.settings().tone.bands[(size_t) b].on = on; ctl.toneChanged(); };

        const bool cut = kind == singdsp::ToneBandKind::LowCut;
        col.freq.setNormalisableRange(logRange(20.0, cut ? 300.0 : 20000.0, roundHz));
        col.freq.textFromValueFunction = [](double v) { return hzText(v); };
        col.freq.valueFromTextFunction = [](const juce::String& s) { return parseNumber(s); };
        col.freq.setDoubleClickReturnValue(true, d.freqHz);
        col.freq.onValueChange = [this, b] {
            if (pulling) return;
            ctl.settings().tone.bands[(size_t) b].freqHz = (float) cols[(size_t) b].freq.getValue();
            ctl.toneChanged();
        };
        if (cut) continue;
        addChildComponent(col.gain);
        addChildComponent(col.q);
        col.gain.setRange(-12.0, 12.0, 0.1);
        col.gain.textFromValueFunction = [](double v) { return dbText(v); };
        col.gain.valueFromTextFunction = [](const juce::String& s) { return parseNumber(s); };
        col.gain.setDoubleClickReturnValue(true, 0.0);
        col.gain.onValueChange = [this, b] {
            if (pulling) return;
            ctl.settings().tone.bands[(size_t) b].gainDb = ownGainFor((float) cols[(size_t) b].gain.getValue(), b, ctl.settings().toneTilt);
            ctl.toneChanged();
        };
        const double qHi = kind == singdsp::ToneBandKind::Bell ? 8.0 : 2.0;
        col.q.setNormalisableRange(logRange(0.3, qHi, [](double v) { return std::round(v * 100.0) / 100.0; }));
        col.q.textFromValueFunction = [](double v) { return qText(v); };
        col.q.valueFromTextFunction = [](const juce::String& s) { return parseNumber(s); };
        col.q.setDoubleClickReturnValue(true, d.q);
        col.q.onValueChange = [this, b] {
            if (pulling) return;
            ctl.settings().tone.bands[(size_t) b].q = (float) cols[(size_t) b].q.getValue();
            ctl.toneChanged();
        };
    }

    // spectrum analysis: 4096-point FFT, Hann window, 1/6-octave smoothing per display point
    fft = std::make_unique<juce::dsp::FFT>(12);
    ringPre.assign(4096, 0.0f);
    ringPost.assign(4096, 0.0f);
    tmp[0].assign(2048, 0.0f);
    tmp[1].assign(2048, 0.0f);
    fftBuf.assign(8192, 0.0f);
    window.resize(4096);
    for (int i = 0; i < 4096; ++i) window[(size_t) i] = 0.5f - 0.5f * std::cos(juce::MathConstants<float>::twoPi * (float) i / 4096.0f);
    specPre.assign(ToneGraph::kPoints, -90.0f);
    specPost.assign(ToneGraph::kPoints, -90.0f);

    pull();
    applyViewMode();
    ctl.addChangeListener(this);
    live = false;   // the spectrum runs only while 자세히 is open and the window shows (timerCallback)
    startTimerHz(30);
}

void ToneView::setOpen(bool o)
{
    open = o;
    more.setOpen(o);
    applyViewMode();
}

// 심플: handle (no value), 목소리 맞추기, 처음대로 and a status line only when there is news; 고급: everything
void ToneView::applyViewMode()
{
    simple = simpleView(ctl);
    const bool o = detailShown();
    tiltV.setVisible(!simple);
    more.setVisible(!simple);
    refreshSimple();
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &plate, &compareBtn, &levelL, &levelOn, &levelV, &graphView, &slope })
        comp->setVisible(o);
    for (int b = 0; b < singdsp::ToneParams::kBands; ++b) {
        auto& col = cols[(size_t) b];
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &col.name, &col.on, &col.freq }) comp->setVisible(o);
        if (b > 0) {
            col.gain.setVisible(o);
            col.q.setVisible(o);
        }
    }
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
    repaint();
}

void ToneView::syncNow()
{
    pull();
    refreshSimple();
}

void ToneView::refreshSimple()
{
    const auto& m = ctl.toneMatch();
    const auto t = ctl.appliedTone();
    const bool lis = m.state == ToneMatchStatus::State::Listening;
    const bool undo = m.state == ToneMatchStatus::State::Done && m.hasResult;
    const auto btn = lis ? K("그만") : K("목소리 맞추기");
    if (matchBtn.getButtonText() != btn) matchBtn.setButtonText(btn);
    juce::String msg;
    juce::Colour colour = theme::sub;
    if (lis) {
        msg = m.note;
        colour = theme::text;
        progress.setValue(m.progress);
    } else if (m.state == ToneMatchStatus::State::Failed) {
        msg = m.note;
        colour = kWarm;
    } else if (undo) {
        // "맞췄어요. 자세히에서 더 고칠 수 있어요": 심플 has no 자세히, so only the first sentence
        msg = simple ? m.note.upToFirstOccurrenceOf(".", false, false) : m.note;
    } else if (t.bypass) {
        msg = K("꺼짐 · 원래 목소리");
    } else if (t.isNeutral()) {
        msg = K("원래 목소리 그대로");
    } else {
        msg = K("적용 중 · 말·노래 모두");
    }
    status.setText(msg);
    status.setColour(colour);
    for (auto* c : std::initializer_list<juce::Component*> { &tilt, &resetBtn }) c->setEnabled(!lis);
    // 심플: the status line only while it has news (listening, a problem, a result to undo)
    const bool row = !simple || lis || undo || m.state == ToneMatchStatus::State::Failed;
    status.setVisible(row);
    tilt.setTooltip(tiltL.text() + " " + tiltV.text());
    if (lis != listening || undo != undoShown || row != statusRow) {
        const bool grow = row != statusRow;
        listening = lis;
        undoShown = undo;
        statusRow = row;
        progress.setVisible(lis);
        undoBtn.setVisible(undo);
        if (grow) {
            if (onSizeChanged) onSizeChanged();
            else setSize(preferredSize().x, preferredSize().y);
        }
        resized();
    }
}

ToneView::~ToneView()
{
    ctl.engine().toneScope().wanted.store(false);
    ctl.removeChangeListener(this);
}

void ToneView::setDemo(bool on)
{
    demo = on;
    if (!on) return;
    ctl.engine().toneScope().wanted.store(false);
    // a made-up voice: the speech target curve, a little more low end, after it the EQ's response
    const auto t = ctl.appliedTone();
    levelV.setText(!t.autoLevel || t.isNeutral() ? juce::String("-") : dbText(1.2));   // a made-up correction
    std::vector<float> a(ToneGraph::kPoints), b(ToneGraph::kPoints);
    for (int i = 0; i < ToneGraph::kPoints; ++i) {
        const double hz = ToneGraph::pointHz(i);
        const double k = 17.0 + 3.0 * std::log2(hz / 1000.0);
        const int k0 = juce::jlimit(0, singdsp::ToneMatchResult::kThirds - 2, (int) std::floor(k));
        const double f = juce::jlimit(0.0, 1.0, k - k0);
        double db = singdsp::ToneMatcher::targetDb(k0, false) * (1.0 - f) + singdsp::ToneMatcher::targetDb(k0 + 1, false) * f;
        db += 3.0 * std::exp(-std::pow(std::log2(hz / 250.0), 2.0)) + 1.5 * std::sin(hz / 37.0) - 88.0;   // about -23 dBFS at the top
        if (hz < 70.0) db -= 12.0 * std::log2(70.0 / hz);
        a[(size_t) i] = (float) db;
        b[(size_t) i] = (float) (db + singdsp::VoiceTone::responseDb(t, hz, 48000.0));
    }
    graphView.setSpectra(a, b, true);
}

void ToneView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (simple != simpleView(ctl)) applyViewMode();
    pull();
    refreshSimple();
    if (demo) setDemo(true);
}

void ToneView::pull()
{
    const juce::ScopedValueSetter<bool> guard(pulling, true);
    toneOn.setOn(!ctl.settings().tone.bypass);
    tilt.setValue(ctl.settings().toneTilt, juce::dontSendNotification);
    tiltV.setText(tiltText(tilt.getValue()));
    const auto t = ctl.appliedTone();   // gains as applied (own + handle); everything else is the own setting
    makePrimary(compareBtn, t.bypass);
    const auto cmp = t.bypass ? K("원래 소리 듣는 중") : K("원래 소리 듣기");
    if (compareBtn.getButtonText() != cmp) compareBtn.setButtonText(cmp);
    levelOn.setOn(t.autoLevel);
    slope.setSelected(t.lowCutSlope == 24 ? 1 : 0);
    for (int b = 0; b < singdsp::ToneParams::kBands; ++b) {
        auto& col = cols[(size_t) b];
        const auto& band = t.bands[(size_t) b];
        col.on.setOn(band.on);
        if (!col.freq.editing()) col.freq.setValue(band.freqHz, juce::dontSendNotification);
        if (!col.gain.editing()) col.gain.setValue(band.gainDb, juce::dontSendNotification);
        if (!col.q.editing()) col.q.setValue(band.q, juce::dontSendNotification);
        for (auto* v : { &col.freq, &col.gain, &col.q }) v->setEnabled(band.on);
        col.name.setColour(band.on ? theme::text : theme::sub);
    }
    slope.setEnabled(t.bands[0].on);
    graphView.repaint();
}

void ToneView::timerCallback()
{
    if (demo) return;
    // the spectrum (samples handed over, FFT) only while 자세히 is open and the window shows
    const bool showing = isShowing();
    const bool want = showing && detailShown();
    if (want != live) {
        live = want;
        ctl.engine().toneScope().wanted.store(want);
        if (!want) ctl.engine().toneScope().drain();
        startTimerHz(showing ? 30 : 4);
    }
    if (showing) refreshSimple();   // 목소리 맞추기 progress
    if (!want) return;
    const auto t = ctl.appliedTone();
    levelV.setText(!t.autoLevel || t.isNeutral() ? juce::String("-") : dbText(ctl.engine().toneLevelDb()));
    analyse();
}

void ToneView::analyse()
{
    auto& tap = ctl.engine().toneScope();
    float* d[2] = { tmp[0].data(), tmp[1].data() };
    for (int got; (got = tap.pull(d, (int) tmp[0].size())) > 0;) {
        for (int i = 0; i < got; ++i) {
            ringPre[(size_t) ringPos] = tmp[0][(size_t) i];
            ringPost[(size_t) ringPos] = tmp[1][(size_t) i];
            ringPos = (ringPos + 1) & 4095;
        }
        fresh += got;
    }
    if (fresh < 1024) return;
    fresh = 0;
    const double fs = sampleRateOf(ctl);
    const double binHz = fs / 4096.0;
    std::vector<float> mag[2];
    double peak = -200.0;
    for (int w = 0; w < 2; ++w) {
        const auto& ring = w == 0 ? ringPre : ringPost;
        std::fill(fftBuf.begin(), fftBuf.end(), 0.0f);
        for (int i = 0; i < 4096; ++i) fftBuf[(size_t) i] = ring[(size_t) ((ringPos + i) & 4095)] * window[(size_t) i];
        fft->performFrequencyOnlyForwardTransform(fftBuf.data(), true);
        mag[w].assign(2049, 0.0f);
        for (int k = 0; k <= 2048; ++k) mag[w][(size_t) k] = fftBuf[(size_t) k] * fftBuf[(size_t) k];
    }
    std::vector<float> db[2];
    for (int w = 0; w < 2; ++w) {
        db[w].resize(ToneGraph::kPoints);
        for (int i = 0; i < ToneGraph::kPoints; ++i) {
            const double hz = ToneGraph::pointHz(i);
            int lo = (int) std::ceil(hz * std::pow(2.0, -1.0 / 12.0) / binHz), hi = (int) std::floor(hz * std::pow(2.0, 1.0 / 12.0) / binHz);
            lo = juce::jlimit(1, 2048, lo);
            hi = juce::jlimit(1, 2048, hi);
            double s = 0.0;
            int n = 0;
            for (int k = lo; k <= hi; ++k) { s += mag[w][(size_t) k]; ++n; }
            if (n == 0) { s = mag[w][(size_t) juce::jlimit(1, 2048, (int) std::lround(hz / binHz))]; n = 1; }
            // band power as the level of a sine with the same power (Hann window: a full-scale sine's
            // bins add up to 3 N^2 / 32 on one side) -> dBFS
            const double v = 10.0 * std::log10(s / (3.0 * 4096.0 * 4096.0 / 32.0) + 1e-20);
            db[w][(size_t) i] = (float) v;
            if (w == 0) peak = std::max(peak, v);
        }
    }
    if (peak < -90.0) {   // nothing to show (silence): let the old picture fade
        for (int w = 0; w < 2; ++w)
            for (auto& v : (w == 0 ? specPre : specPost)) v = std::max(-90.0f, v - 3.0f);
    } else {
        for (int w = 0; w < 2; ++w) {
            auto& sp = w == 0 ? specPre : specPost;
            for (int i = 0; i < ToneGraph::kPoints; ++i) {
                const float target = juce::jlimit(-90.0f, 0.0f, db[w][(size_t) i]);
                sp[(size_t) i] += (target - sp[(size_t) i]) * (target > sp[(size_t) i] ? 0.6f : 0.25f);
            }
        }
        haveSpec = true;
    }
    graphView.setSpectra(specPre, specPost, haveSpec);
}

void ToneView::paint(juce::Graphics& g) { g.fillAll(panel); }

void ToneView::paintOverChildren(juce::Graphics& g)
{
    // a small picture of each band's shape left of its name: low cut, shelf, bell, shelf
    const auto t = ctl.settings().tone;
    for (int b = 0; detailShown() && b < singdsp::ToneParams::kBands; ++b) {
        const auto nb = cols[(size_t) b].name.getBounds().toFloat();
        const auto box = juce::Rectangle<float>(nb.getX() - kIconW - 5.0f, nb.getCentreY() - 6.0f, (float) kIconW, 12.0f);
        const float x0 = box.getX(), x1 = box.getRight(), w = box.getWidth();
        const float hi = box.getY() + 1.5f, mid = box.getCentreY(), lo = box.getBottom() - 1.5f;
        juce::Path path;
        switch (singdsp::ToneParams::kind(b)) {
            case singdsp::ToneBandKind::LowCut:
                path.startNewSubPath(x0, lo);
                path.cubicTo(x0 + w * 0.3f, lo, x0 + w * 0.35f, hi, x0 + w * 0.6f, hi);
                path.lineTo(x1, hi);
                break;
            case singdsp::ToneBandKind::LowShelf:
                path.startNewSubPath(x0, hi);
                path.lineTo(x0 + w * 0.25f, hi);
                path.cubicTo(x0 + w * 0.5f, hi, x0 + w * 0.5f, lo, x0 + w * 0.75f, lo);
                path.lineTo(x1, lo);
                break;
            case singdsp::ToneBandKind::HighShelf:
                path.startNewSubPath(x0, lo);
                path.lineTo(x0 + w * 0.25f, lo);
                path.cubicTo(x0 + w * 0.5f, lo, x0 + w * 0.5f, hi, x0 + w * 0.75f, hi);
                path.lineTo(x1, hi);
                break;
            default:
                path.startNewSubPath(x0, lo);
                path.lineTo(x0 + w * 0.2f, lo);
                path.cubicTo(x0 + w * 0.42f, lo, x0 + w * 0.38f, hi, x0 + w * 0.5f, hi);
                path.cubicTo(x0 + w * 0.62f, hi, x0 + w * 0.58f, lo, x0 + w * 0.8f, lo);
                path.lineTo(x1, lo);
                break;
        }
        juce::ignoreUnused(mid);
        g.setColour(t.bands[(size_t) b].on ? accent : sub);
        g.strokePath(path, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    g.setColour(line);
    g.drawRect(getLocalBounds(), 1);
}

void ToneView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);
    simplePlate.setBounds(r.removeFromTop(simplePlateH()));
    {
        auto grid = simplePlate.getBounds().reduced(Plate::pad);
        grid = grid.withSizeKeepingCentre(460, grid.getHeight());
        auto a = grid.removeFromTop(30);   // 중저음 <-> 하이 | ---o--- | value (심플: no value)
        grid.removeFromTop(10);
        tiltL.setBounds(a.removeFromLeft(112));
        if (!simple) {
            tiltV.setBounds(a.removeFromRight(76));
            a.removeFromRight(8);
        }
        tilt.setBounds(a.withTrimmedLeft(8));
        auto b = grid.removeFromTop(34).withSizeKeepingCentre(140 + 10 + 100, 34);
        matchBtn.setBounds(b.removeFromLeft(140));
        b.removeFromLeft(10);
        resetBtn.setBounds(b.removeFromLeft(100).withSizeKeepingCentre(100, 30));
        if (!statusRow) return;
        grid.removeFromTop(10);
        auto d = grid.removeFromTop(30);
        grid.removeFromTop(10);
        if (undoShown) {
            undoBtn.setBounds(d.removeFromRight(88).withSizeKeepingCentre(88, 28));
            d.removeFromRight(10);
        }
        if (listening) {
            status.setBounds(d.removeFromLeft(200));
            d.removeFromLeft(12);
            progress.setBounds(d.withSizeKeepingCentre(d.getWidth(), 10));
        } else {
            status.setBounds(d);
        }
        if (simple) return;
        more.setBounds(grid.removeFromTop(30));
    }
    if (!detailShown()) return;
    r.removeFromTop(12);
    plate.setBounds(r.removeFromTop(kPlateH));
    auto c = plate.getBounds().reduced(Plate::pad);
    {   // [원래 소리 듣기]  크기 맞춤 (chip) +1.2 dB
        auto a = c.removeFromTop(30);
        compareBtn.setBounds(a.removeFromLeft(140).withSizeKeepingCentre(140, 30));
        a.removeFromLeft(24);
        levelL.setBounds(a.removeFromLeft(64));
        a.removeFromLeft(8);
        levelOn.setBounds(a.removeFromLeft(56).withSizeKeepingCentre(56, 26));
        a.removeFromLeft(10);
        levelV.setBounds(a.removeFromLeft(80));
    }
    c.removeFromTop(12);
    graphView.setBounds(c.removeFromTop(kGraphH));
    c.removeFromTop(12);
    // six columns under the plot area (the plot starts 34 px in: the dB labels)
    auto table = c.removeFromTop(kTableH).withTrimmedLeft(34).withTrimmedRight(40);   // under the plot (EQ axis left, dBFS axis right)
    const int gap = 10, n = singdsp::ToneParams::kBands;
    const int w = (table.getWidth() - (n - 1) * gap) / n;
    for (int b = 0; b < n; ++b) {
        auto col = table.removeFromLeft(w);
        if (b < n - 1) table.removeFromLeft(gap);
        auto& cc = cols[(size_t) b];
        auto top = col.removeFromTop(26);
        cc.on.setBounds(top.removeFromRight(kChipW).withSizeKeepingCentre(kChipW, 24));
        top.removeFromRight(6);           // room between the name and its switch
        top.removeFromLeft(kIconW + 5);   // the band's shape (paintOverChildren)
        cc.name.setBounds(top);
        col.removeFromTop(8);
        cc.freq.setBounds(col.removeFromTop(28));
        col.removeFromTop(8);
        auto gr = col.removeFromTop(28);
        col.removeFromTop(8);
        auto qr = col.removeFromTop(28);
        if (b == 0) slope.setBounds(gr);
        else {
            cc.gain.setBounds(gr);
            cc.q.setBounds(qr);
        }
    }
}

}  // namespace sm::ui
