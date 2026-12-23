#include "ui/Widgets.h"

namespace sm::ui {

using namespace sm::theme;

juce::String noteName(int pc)
{
    static const char* n[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return juce::isPositiveAndBelow(pc, 12) ? juce::String(n[pc]) : juce::String("-");
}

// ------------------------------------------------------------------ Plate
juce::Rectangle<int> Plate::content() const
{
    auto r = getLocalBounds().reduced(pad);
    if (title.isNotEmpty()) r.removeFromTop(headingH);
    return r;
}

void Plate::paint(juce::Graphics& g)
{
    fillBox(g, getLocalBounds().toFloat(), 8.0f, bg, line);
    if (title.isNotEmpty())
        drawText(g, title, { (float) pad, (float) pad, (float) getWidth() - 2.0f * pad, 18.0f }, font(13.0f, true), sub);
}

// ------------------------------------------------------------------ HeaderBar
HeaderBar::HeaderBar(juce::String name) : title(std::move(name))
{
    addAndMakeVisible(closeBtn);
    closeBtn.onClick = [this] {
        if (auto* w = findParentComponentOfClass<juce::DocumentWindow>()) w->closeButtonPressed();
    };
}

void HeaderBar::CloseButton::paintButton(juce::Graphics& g, bool over, bool down)
{
    const auto r = getLocalBounds().toFloat();
    if (over || down) fillBox(g, r, 6.0f, down ? line : panel, juce::Colours::transparentBlack);
    const auto c = r.getCentre();
    const float k = 5.0f;
    g.setColour(over ? theme::text : sub);
    g.drawLine(c.x - k, c.y - k, c.x + k, c.y + k, 1.6f);
    g.drawLine(c.x - k, c.y + k, c.x + k, c.y - k, 1.6f);
}

void HeaderBar::paint(juce::Graphics& g)
{
    g.fillAll(panel2);
    g.setColour(line);
    g.fillRect(0, getHeight() - 1, getWidth(), 1);
    drawText(g, title, { 14.0f, 0.0f, 200.0f, (float) getHeight() - 1.0f }, font(14.0f, true), text,
             juce::Justification::centredLeft);
    if (right == nullptr && status.isNotEmpty())
        drawText(g, status, { 0.0f, 0.0f, (float) closeBtn.getX() - 8.0f, (float) getHeight() - 1.0f }, font(13.0f), sub,
                 juce::Justification::centredRight);
}

void HeaderBar::resized()
{
    const int h = getHeight() - 1;
    closeBtn.setBounds(getWidth() - 8 - 30, (h - 30) / 2, 30, 30);
    if (right != nullptr)
        right->setTopLeftPosition(closeBtn.getX() - 10 - right->getWidth(), (h - right->getHeight()) / 2);
}

void HeaderBar::mouseDown(const juce::MouseEvent& e)
{
    if (auto* top = getTopLevelComponent(); top != nullptr && top->isOnDesktop()) dragger.startDraggingComponent(top, e);
}

void HeaderBar::mouseDrag(const juce::MouseEvent& e)
{
    if (auto* top = getTopLevelComponent(); top != nullptr && top->isOnDesktop()) dragger.dragComponent(top, e, nullptr);
}

// ------------------------------------------------------------------ Segmented
Segmented::Segmented(std::vector<Item> it, bool isBig) : items(std::move(it)), big(isBig) {}

void Segmented::setSelected(int i, bool notify)
{
    if (i == sel) return;
    sel = i;
    repaint();
    if (notify && onChange) onChange(sel);
}

void Segmented::setItemText(int i, const juce::String& t, const juce::String& small)
{
    if (juce::isPositiveAndBelow(i, (int) items.size())) {
        items[(size_t) i].text = t;
        items[(size_t) i].small = small;
        repaint();
    }
}

void Segmented::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const float radius = big ? 10.0f : 6.0f;
    juce::Path clip;
    clip.addRoundedRectangle(r, radius);
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(clip);
        const float w = r.getWidth() / (float) items.size();
        for (size_t i = 0; i < items.size(); ++i) {
            const auto cell = juce::Rectangle<float>(r.getX() + w * (float) i, r.getY(), w, r.getHeight());
            const bool on = (int) i == sel;
            const bool en = items[i].enabled && isEnabled();
            g.setColour(on ? accent : panel);
            g.fillRect(cell);
            if (i > 0 && !on && sel != (int) i - 1) {
                g.setColour(line);
                g.fillRect(cell.withWidth(1.0f));
            }
            const auto c = on ? accentInk : (en ? sub : sub.withAlpha(0.45f));
            const auto fMain = big ? font(22.0f, true) : font(12.0f, on);
            const auto fSmall = font(big ? 12.0f : 11.0f);
            const auto& it = items[i];
            if (it.small.isEmpty()) {
                drawText(g, it.text, cell.reduced(4.0f, 0.0f), fMain, c);
            } else {
                const float gap = big ? 8.0f : 5.0f;
                const float w1 = textWidth(it.text, fMain), w2 = textWidth(it.small, fSmall);
                auto rr = cell.withSizeKeepingCentre(juce::jmin(cell.getWidth() - 8.0f, w1 + gap + w2), cell.getHeight());
                drawText(g, it.text, rr.removeFromLeft(w1), fMain, c, juce::Justification::centredLeft);
                rr.removeFromLeft(gap);
                drawText(g, it.small, rr, fSmall, c, juce::Justification::centredLeft);
            }
        }
    }
    g.setColour(line);
    g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
}

void Segmented::mouseDown(const juce::MouseEvent& e)
{
    if (!isEnabled() || items.empty()) return;
    const int i = juce::jlimit(0, (int) items.size() - 1, (int) (e.position.x / ((float) getWidth() / (float) items.size())));
    if (items[(size_t) i].enabled) setSelected(i, true);
}

// ------------------------------------------------------------------ Bar
void Bar::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const float radius = r.getHeight() * 0.5f;
    fillBox(g, r, radius, panel2, juce::Colours::transparentBlack);
    if (value > 0.0f) {
        juce::Graphics::ScopedSaveState ss(g);
        juce::Path clip;
        clip.addRoundedRectangle(r, radius);
        g.reduceClipRegion(clip);
        g.setColour(isEnabled() ? accent : sub);
        g.fillRect(r.withWidth(r.getWidth() * juce::jlimit(0.0f, 1.0f, value)));
    }
    g.setColour(line);
    g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
}

void Bar::mouseDown(const juce::MouseEvent& e)
{
    if (onSeek && isEnabled()) onSeek(juce::jlimit(0.0f, 1.0f, e.position.x / (float) juce::jmax(1, getWidth())));
}

void Bar::mouseDrag(const juce::MouseEvent& e) { mouseDown(e); }

// ------------------------------------------------------------------ Text / Pill / Badge / Chip
void Text::paint(juce::Graphics& g)
{
    const auto f = font(size, isBold);
    juce::String s = txt;
    if (dots && textWidth(s, f) > (float) getWidth()) {
        const juce::String ell("...");
        int n = s.length();
        while (n > 0 && textWidth(s.substring(0, n) + ell, f) > (float) getWidth()) --n;
        s = s.substring(0, n).trimEnd() + ell;
    }
    if (inkCentred && s.isNotEmpty()) {
        // the drawn outline's own box in the middle, on whole pixels ("1" sits left in its advance, "−" is
        // low: centring the advance box would leave them off by a pixel or two)
        juce::GlyphArrangement ga;
        ga.addLineOfText(f, s, 0.0f, 0.0f);
        juce::Path p;
        ga.createPath(p);
        const auto ink = p.getBounds();
        const auto c = getLocalBounds().toFloat().getCentre();
        const float dx = std::round(c.x - ink.getCentreX()), dy = std::round(c.y - ink.getCentreY());
        g.setColour(isEnabled() ? colour : sub);
        g.fillPath(p, juce::AffineTransform::translation(dx, dy));
        return;
    }
    drawText(g, s, getLocalBounds().toFloat(), f, isEnabled() ? colour : sub, just);
}

void LevelMeter::paint(juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    const float h = juce::jmin(8.0f, r.getHeight());
    auto bar = r.withSizeKeepingCentre(r.getWidth(), h);
    auto lamp = bar.removeFromRight(h);   // clip lamp
    bar.removeFromRight(4.0f);
    fillBox(g, bar, h * 0.5f, panel2, line);
    if (value > 0.0f) {
        // -6 dBFS and up turn yellow
        const float warnAt = 54.0f / 60.0f;
        const auto c = value >= warnAt ? juce::Colour(0xffe0b050) : accent;
        g.setColour(c);
        g.fillRoundedRectangle(bar.withWidth(juce::jmax(h, bar.getWidth() * value)), h * 0.5f);
    }
    fillBox(g, lamp, h * 0.5f, clip ? RecordButton::red : panel2, clip ? RecordButton::red : line);
}

void RecordButton::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    fillBox(g, r, r.getHeight() * 0.5f, rec ? juce::Colour(0xff3a2523) : panel2, rec ? red : line);
    // red dot + label, centred as one group
    const auto f = font(13.0f, rec);
    const float dot = 8.0f, gap = 6.0f;
    const float w = dot + gap + textWidth(txt, f);
    const float x0 = r.getCentreX() - w * 0.5f;
    g.setColour(red);
    g.fillEllipse(x0, r.getCentreY() - dot * 0.5f, dot, dot);
    drawText(g, txt, { x0 + dot + gap, r.getY(), w - dot - gap + 2.0f, r.getHeight() }, f, text,
             juce::Justification::centredLeft);
}

void Pill::paint(juce::Graphics& g)
{
    fillBox(g, getLocalBounds().toFloat(), 6.0f, panel, line);
    drawText(g, txt, getLocalBounds().toFloat().reduced(4.0f, 0.0f), font(13.0f), isEnabled() ? text : sub);
}

void Badge::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    fillBox(g, r, r.getHeight() * 0.5f, active ? accent : panel2, active ? accent : line);
    drawText(g, txt, r.reduced(6.0f, 0.0f), font(12.0f, active), active ? accentInk : sub);
}

void Chip::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const bool on = state && isEnabled();
    const auto fill = hasOnColour ? onColour : accent;
    fillBox(g, r, r.getHeight() * 0.5f, on ? fill : panel2, on ? fill : line);
    const auto label = this->label();
    drawText(g, label, r, font(13.0f, on), on ? (hasOnColour ? juce::Colours::white : accentInk) : (isEnabled() ? sub : sub.withAlpha(0.5f)));
}

void Chip::mouseDown(const juce::MouseEvent&)
{
    if (!isEnabled()) return;
    state = !state;
    repaint();
    if (onChange) onChange(state);
}

// ------------------------------------------------------------------ FoldRow / FieldBox
static juce::String fitWithDots(const juce::String& s, const juce::Font& f, float w)
{
    if (textWidth(s, f) <= w) return s;
    const juce::String dots("...");
    int n = s.length();
    while (n > 0 && textWidth(s.substring(0, n) + dots, f) > w) --n;
    return s.substring(0, n).trimEnd() + dots;
}

void FoldRow::paint(juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour(line);
    g.fillRect(r.removeFromTop(1.0f));
    // arrow: a small flat triangle (down = closed, up = open)
    auto a = r.removeFromRight(16.0f).withSizeKeepingCentre(10.0f, 6.0f);
    juce::Path p;
    if (open) p.addTriangle(a.getX(), a.getBottom(), a.getRight(), a.getBottom(), a.getCentreX(), a.getY());
    else p.addTriangle(a.getX(), a.getY(), a.getRight(), a.getY(), a.getCentreX(), a.getBottom());
    g.setColour(sub);
    g.fillPath(p);
    r.removeFromRight(8.0f);
    const auto ft = font(14.0f), fs = font(13.0f);
    const float tw = textWidth(title, ft) + 2.0f;
    drawText(g, title, r.removeFromLeft(tw), ft, text, juce::Justification::centredLeft);
    r.removeFromLeft(16.0f);
    drawText(g, fitWithDots(status, fs, r.getWidth()), r, fs, sub, juce::Justification::centredRight);
}

void FoldRow::mouseDown(const juce::MouseEvent&)
{
    open = !open;
    repaint();
    if (onToggle) onToggle(open);
}

void FieldBox::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    fillBox(g, r.reduced(0.5f), 6.0f, panel, line);
    const auto f = font(13.0f);
    const auto inner = r.reduced(10.0f, 0.0f);
    juce::String s = txt;
    if (keepEnd && textWidth(s, f) > inner.getWidth()) {
        int from = 0;
        while (from < s.length() && textWidth("..." + s.substring(from), f) > inner.getWidth()) ++from;
        s = "..." + s.substring(from);
    }
    drawText(g, keepEnd ? s : fitWithDots(txt, f, inner.getWidth()), inner, f, warning ? juce::Colour(0xffe0b050) : (isEnabled() ? text : sub),
             juce::Justification::centredLeft);
}

// ------------------------------------------------------------------ NoteKeys
juce::Rectangle<float> NoteKeys::keyRect(int pc) const
{
    // 14-column grid like the mock-up; black keys on the top row, white keys below
    static const int col[12] = { 0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12 };
    static const bool black[12] = { false, true, false, true, false, false, true, false, true, false, true, false };
    const float gap = 6.0f;
    const float W = (float) getWidth();
    const float cw = (W - 13.0f * gap) / 14.0f;
    const float x = (float) col[pc] * (cw + gap);
    const float w = 2.0f * cw + gap;
    if (black[pc]) return { x, 0.0f, w, 40.0f };
    return { x, 48.0f, w, 46.0f };
}

void NoteKeys::paint(juce::Graphics& g)
{
    for (int pc = 0; pc < 12; ++pc) {
        const auto r = keyRect(pc);
        const bool on = notes[(size_t) pc];
        const bool en = isEnabled();
        fillBox(g, r, 6.0f, on && en ? accent : panel2, on && en ? accent : line);
        if (pc == current) {
            g.setColour(text);
            g.drawRoundedRectangle(r.reduced(1.0f), 6.0f, 2.0f);
        }
        drawText(g, noteName(pc), r, font(14.0f, on), on && en ? accentInk : sub);
    }
}

void NoteKeys::mouseDown(const juce::MouseEvent& e)
{
    if (!isEnabled()) return;
    for (int pc = 0; pc < 12; ++pc)
        if (keyRect(pc).contains(e.position)) {
            if (onToggle) onToggle(pc);
            return;
        }
}

// ------------------------------------------------------------------ Piano
static const int whitePc[7] = { 0, 2, 4, 5, 7, 9, 11 };

juce::Rectangle<float> Piano::whiteRect(int wi) const
{
    const float ww = (float) getWidth() / 21.0f;
    return { ww * (float) wi, 0.0f, ww, (float) getHeight() };
}

int Piano::hit(juce::Point<float> p) const
{
    const float ww = (float) getWidth() / 21.0f;
    const float bh = (float) getHeight() * 0.58f;
    if (p.y < bh) {
        for (int wi = 0; wi < 21; ++wi) {
            const int pc = whitePc[wi % 7];
            if (pc == 4 || pc == 11) continue;  // no black key after E and B
            const float bx = ww * (float) (wi + 1) - ww * 0.3f;
            if (p.x >= bx && p.x < bx + ww * 0.6f) return (pc + 1) % 12;
        }
    }
    const int wi = juce::jlimit(0, 20, (int) (p.x / ww));
    return whitePc[wi % 7];
}

void Piano::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    const float ww = r.getWidth() / 21.0f;
    const float bh = r.getHeight() * 0.58f;
    const int curPc = currentMidi >= 0 ? currentMidi % 12 : -1;
    const int curOct = currentMidi >= 0 ? juce::jlimit(0, 2, (currentMidi - lowest) / 12) : -1;

    juce::Graphics::ScopedSaveState ss(g);
    juce::Path clip;
    clip.addRoundedRectangle(r, 4.0f);
    g.reduceClipRegion(clip);

    const juce::Colour whiteOn(0xfffafaf8), whiteOff(0xff6f716c), blackOn(0xff2a2c29), blackOff(0xff50534e),
        sep(0xffb8b8b2);
    for (int wi = 0; wi < 21; ++wi) {
        const int pc = whitePc[wi % 7];
        const auto k = whiteRect(wi);
        const bool cur = pc == curPc && wi / 7 == curOct;
        g.setColour(cur ? accent : (notes[(size_t) pc] ? whiteOn : whiteOff));
        g.fillRect(k);
        g.setColour(sep);
        g.fillRect(k.withX(k.getRight() - 1.0f).withWidth(1.0f));
    }
    for (int wi = 0; wi < 21; ++wi) {
        const int wpc = whitePc[wi % 7];
        if (wpc == 4 || wpc == 11 || wi == 20) continue;
        const int pc = (wpc + 1) % 12;
        const auto k = juce::Rectangle<float>(ww * (float) (wi + 1) - ww * 0.3f, 0.0f, ww * 0.6f, bh);
        const bool cur = pc == curPc && wi / 7 == curOct;
        g.setColour(cur ? accent : (notes[(size_t) pc] ? blackOn : blackOff));
        g.fillRoundedRectangle(k.withTrimmedTop(-3.0f), 3.0f);
    }
    g.setColour(line);
    g.drawRoundedRectangle(r.reduced(0.5f), 4.0f, 1.0f);
}

void Piano::mouseDown(const juce::MouseEvent& e)
{
    if (!isEnabled()) return;
    pressedPc = hit(e.position);
    if (onKey) onKey(pressedPc, true);
}

void Piano::mouseUp(const juce::MouseEvent&)
{
    if (pressedPc >= 0 && onKey) onKey(pressedPc, false);
    pressedPc = -1;
}

// ------------------------------------------------------------------ TuneRing
void TuneRing::setReading(bool voiced, int midi, float cents)
{
    const bool changed = voiced != hasNote || midi != note || std::abs(cents - centsOff) > 0.5f;
    hasNote = voiced;
    note = midi;
    centsOff = cents;
    if (changed) repaint();
}

void TuneRing::paint(juce::Graphics& g)
{
    const float s = (float) juce::jmin(getWidth(), getHeight()) / 270.0f;
    const auto c = getLocalBounds().toFloat().getCentre();
    auto P = [&](float r, float deg) {
        const float a = juce::degreesToRadians(deg);
        return juce::Point<float>(c.x + r * s * std::sin(a), c.y - r * s * std::cos(a));
    };

    g.setColour(line);
    g.drawEllipse(c.x - 98 * s, c.y - 98 * s, 196 * s, 196 * s, 1.5f * s);

    for (int i = 0; i <= 20; ++i) {
        const float cents = -100.0f + 10.0f * (float) i;
        const float deg = cents * 1.3f;
        const bool major = i % 5 == 0;
        g.setColour(sub);
        g.drawLine({ P(98.0f, deg), P(major ? 88.0f : 92.0f, deg) }, (major ? 1.6f : 1.0f) * s);
    }
    const char* labels[5] = { "-100", "-50", "0", "+50", "+100" };
    for (int i = 0; i < 5; ++i) {
        const float deg = (-100.0f + 50.0f * (float) i) * 1.3f;
        const auto p = P(115.0f, deg);
        drawText(g, labels[i], juce::Rectangle<float>(40.0f * s, 16.0f * s).withCentre(p), font(11.0f * s), sub);
    }

    if (hasNote) {
        const float deg = juce::jlimit(-100.0f, 100.0f, centsOff) * 1.3f;
        g.setColour(accent);
        juce::Path needle;
        needle.startNewSubPath(P(84.0f, deg));
        needle.lineTo(P(106.0f, deg));
        g.strokePath(needle, juce::PathStrokeType(4.0f * s, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    g.setColour(panel2);
    g.fillEllipse(c.x - 66 * s, c.y - 66 * s, 132 * s, 132 * s);
    g.setColour(hasNote ? accent : line);
    g.drawEllipse(c.x - 66 * s, c.y - 66 * s, 132 * s, 132 * s, 2.0f * s);

    const juce::String name = hasNote ? noteName(((note % 12) + 12) % 12) : juce::String("-");
    drawText(g, name, juce::Rectangle<float>(120.0f * s, 70.0f * s).withCentre({ c.x, c.y - 8.0f * s }),
             font(64.0f * s, true), hasNote ? accent : sub);
    const juce::String cap = hasNote ? (juce::String(juce::roundToInt(centsOff)) + juce::String::fromUTF8(" 센트"))
                                     : juce::String::fromUTF8("소리 없음");
    drawText(g, cap, juce::Rectangle<float>(110.0f * s, 18.0f * s).withCentre({ c.x, c.y + 40.0f * s }), font(12.0f * s),
             sub);
}

}  // namespace sm::ui
