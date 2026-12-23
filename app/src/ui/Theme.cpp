#include "ui/Theme.h"

#include <map>

namespace sm::theme {

juce::Font font(float px, bool bold)
{
    return juce::Font(juce::FontOptions(fontName, px, bold ? juce::Font::bold : juce::Font::plain).withPointHeight(px));
}

float textWidth(const juce::String& s, const juce::Font& f)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText(f, s, 0.0f, 0.0f);
    return ga.getBoundingBox(0, -1, true).getWidth();
}

// ink extent of reference glyphs ("가Ag") relative to the baseline, per font
static std::pair<float, float> inkExtent(const juce::Font& f)
{
    static std::map<juce::String, std::pair<float, float>> cache;
    const auto key = juce::String(f.getHeight(), 3) + (f.isBold() ? "b" : "r") + f.getTypefaceName();
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;

    juce::GlyphArrangement ga;
    ga.addLineOfText(f, juce::String::fromUTF8("\xea\xb0\x80" "A"), 0.0f, 0.0f);  // "가A"
    juce::Path p;
    ga.createPath(p);
    auto b = p.getBounds();
    std::pair<float, float> e { b.getY(), b.getBottom() };  // top (negative), bottom (~0)
    if (b.isEmpty()) e = { -f.getAscent() * 0.75f, 0.0f };
    cache[key] = e;
    return e;
}

void drawText(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, const juce::Font& f,
              juce::Colour c, juce::Justification hj)
{
    if (s.isEmpty()) return;
    const auto [top, bottom] = inkExtent(f);
    const float baseline = area.getCentreY() - (top + bottom) * 0.5f;
    g.setColour(c);
    g.setFont(f);

    juce::String t = s;
    const float w = textWidth(t, f);
    if (w > area.getWidth() + 0.5f) {  // never overflow: shorten with an ellipsis
        while (t.length() > 1 && textWidth(t + juce::String::fromUTF8("\xe2\x80\xa6"), f) > area.getWidth())
            t = t.dropLastCharacters(1);
        t += juce::String::fromUTF8("\xe2\x80\xa6");
    }
    const float tw = textWidth(t, f);
    float x = area.getX();
    if (hj.testFlags(juce::Justification::horizontallyCentred)) x = area.getCentreX() - tw * 0.5f;
    else if (hj.testFlags(juce::Justification::right)) x = area.getRight() - tw;

    juce::GlyphArrangement ga;
    ga.addLineOfText(f, t, x, baseline);
    ga.draw(g);
}

void drawTextInkCentred(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, const juce::Font& f,
                        juce::Colour c)
{
    if (s.isEmpty()) return;
    juce::GlyphArrangement ga;
    ga.addLineOfText(f, s, 0.0f, 0.0f);
    juce::Path p;
    ga.createPath(p);
    const auto ink = p.getBounds();
    if (ink.isEmpty() || ink.getWidth() > area.getWidth()) {
        drawText(g, s, area, f, c);
        return;
    }
    ga.moveRangeOfGlyphs(0, -1, area.getCentreX() - ink.getCentreX(), area.getCentreY() - ink.getCentreY());
    g.setColour(c);
    g.setFont(f);
    ga.draw(g);
}

void drawDualLabel(juce::Graphics& g, const juce::String& ko, const juce::String& en, juce::Rectangle<float> area,
                   juce::Justification hj, float koPx, float enPx, bool enabled)
{
    const auto fk = font(koPx, true);
    const auto fe = font(enPx);
    const float hk = koPx * 1.3f, he = enPx * 1.3f;
    const float total = hk + (en.isNotEmpty() ? he : 0.0f);
    auto r = area.withSizeKeepingCentre(area.getWidth(), total);
    drawText(g, ko, r.removeFromTop(hk), fk, enabled ? text : sub, hj);
    if (en.isNotEmpty()) drawText(g, en, r.removeFromTop(he), fe, enabled ? sub : sub.withAlpha(0.6f), hj);
}

void fillBox(juce::Graphics& g, juce::Rectangle<float> r, float radius, juce::Colour fill, juce::Colour border)
{
    g.setColour(fill);
    g.fillRoundedRectangle(r, radius);
    if (!border.isTransparent()) {
        g.setColour(border);
        g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
    }
}

// ------------------------------------------------------------------ LookAndFeel
LookAndFeel::LookAndFeel()
{
    setDefaultSansSerifTypefaceName(fontName);

    auto scheme = getDarkColourScheme();
    scheme.setUIColour(ColourScheme::windowBackground, panel);
    scheme.setUIColour(ColourScheme::widgetBackground, panel);
    scheme.setUIColour(ColourScheme::menuBackground, panel);
    scheme.setUIColour(ColourScheme::outline, line);
    scheme.setUIColour(ColourScheme::defaultText, text);
    scheme.setUIColour(ColourScheme::defaultFill, accent);
    scheme.setUIColour(ColourScheme::highlightedText, accentInk);
    scheme.setUIColour(ColourScheme::highlightedFill, accent);
    scheme.setUIColour(ColourScheme::menuText, text);
    setColourScheme(scheme);

    setColour(juce::ResizableWindow::backgroundColourId, panel);
    setColour(juce::DocumentWindow::textColourId, text);
    setColour(juce::Label::textColourId, text);
    setColour(juce::TextButton::buttonColourId, panel);
    setColour(juce::TextButton::buttonOnColourId, accent);
    setColour(juce::TextButton::textColourOffId, text);
    setColour(juce::TextButton::textColourOnId, accentInk);
    setColour(juce::ComboBox::backgroundColourId, panel);
    setColour(juce::ComboBox::outlineColourId, line);
    setColour(juce::ComboBox::textColourId, text);
    setColour(juce::ComboBox::arrowColourId, sub);
    setColour(juce::PopupMenu::backgroundColourId, panel);
    setColour(juce::PopupMenu::textColourId, text);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, accentSoft);
    setColour(juce::PopupMenu::highlightedTextColourId, text);
    setColour(juce::Slider::trackColourId, accent);
    setColour(juce::Slider::backgroundColourId, panel2);
    setColour(juce::Slider::thumbColourId, panel);
    setColour(juce::TextEditor::backgroundColourId, panel);
    setColour(juce::TextEditor::outlineColourId, line);
    setColour(juce::TextEditor::textColourId, text);
    setColour(juce::ScrollBar::thumbColourId, line);
    setColour(juce::TooltipWindow::backgroundColourId, panel2);
    setColour(juce::TooltipWindow::textColourId, text);
    setColour(juce::TooltipWindow::outlineColourId, line);
}

void LookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down)
{
    const auto r = b.getLocalBounds().toFloat();
    const bool primary = (bool) b.getProperties().getWithDefault("primary", false) || b.getToggleState();
    const float radius = (float) b.getProperties().getWithDefault("radius", 8.0);
    juce::Colour fill = primary ? accent : panel;
    juce::Colour border = primary ? accent : line;
    if (!b.isEnabled()) { fill = panel2; border = line; }
    else if (down) fill = primary ? accent.darker(0.15f) : panel2;
    else if (over) fill = primary ? accent.brighter(0.08f) : panel2;
    fillBox(g, r, radius, fill, border);
}

juce::Font LookAndFeel::getTextButtonFont(juce::TextButton& b, int)
{
    const bool primary = (bool) b.getProperties().getWithDefault("primary", false) || b.getToggleState();
    return font((float) b.getProperties().getWithDefault("fontPx", 14.0), primary);
}

void LookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    const bool primary = (bool) b.getProperties().getWithDefault("primary", false) || b.getToggleState();
    const auto c = !b.isEnabled() ? sub : (primary ? accentInk : text);
    const auto r = b.getLocalBounds().toFloat().reduced(8.0f, 0.0f);
    const auto en = b.getProperties().getWithDefault("subText", "").toString();
    if (en.isNotEmpty()) {  // "홀드 Hold" style: Korean + small original word on one line
        const auto fk = getTextButtonFont(b, b.getHeight());
        const auto fe = font(11.0f);
        const float wk = textWidth(b.getButtonText(), fk), we = textWidth(en, fe);
        const float gap = 6.0f, total = wk + gap + we;
        auto rr = r.withSizeKeepingCentre(total, r.getHeight());
        drawText(g, b.getButtonText(), rr.removeFromLeft(wk), fk, c, juce::Justification::centredLeft);
        rr.removeFromLeft(gap);
        drawText(g, en, rr, fe, primary ? accentInk : sub, juce::Justification::centredLeft);
        return;
    }
    const auto f = getTextButtonFont(b, b.getHeight());
    auto area = r;
    if ((bool) b.getProperties().getWithDefault("inkCentreX", false)) {   // centre the ink, not the advance box
        juce::GlyphArrangement ga;
        ga.addLineOfText(f, b.getButtonText(), 0.0f, 0.0f);
        juce::Path p;
        ga.createPath(p);
        const auto ink = p.getBounds();
        if (!ink.isEmpty()) area = area.translated(textWidth(b.getButtonText(), f) * 0.5f - ink.getCentreX(), 0.0f);
    }
    drawText(g, b.getButtonText(), area, f, c);
}

void LookAndFeel::drawComboBox(juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box)
{
    const auto r = juce::Rectangle<float>(0, 0, (float) w, (float) h);
    // "active": a choice that changes something (e.g. a voice changer preset) shows in the accent colour
    const bool active = box.isEnabled() && (bool) box.getProperties().getWithDefault("active", false);
    fillBox(g, r, 6.0f, active ? accentSoft : (box.isEnabled() ? panel : panel2), active ? accent : line);
    // small arrow at the right
    const float ax = (float) w - 14.0f, ay = (float) h * 0.5f;
    juce::Path p;
    p.addTriangle(ax - 4.0f, ay - 2.0f, ax + 4.0f, ay - 2.0f, ax, ay + 3.0f);
    g.setColour(active ? accent : (box.isEnabled() ? sub : sub.withAlpha(0.5f)));
    g.fillPath(p);
}

juce::Font LookAndFeel::getComboBoxFont(juce::ComboBox& box)
{
    return font((float) box.getProperties().getWithDefault("fontPx", 13.0));
}

void LookAndFeel::positionComboBoxText(juce::ComboBox& box, juce::Label& label)
{
    // text centred in the whole box; keep clear of the arrow on both sides (symmetric)
    label.setBounds(22, 0, juce::jmax(10, box.getWidth() - 44), box.getHeight());
    label.setFont(getComboBoxFont(box));
    label.setJustificationType(juce::Justification::centred);
}

juce::PopupMenu::Options LookAndFeel::getOptionsForComboBoxPopupMenu(juce::ComboBox& box, juce::Label& label)
{
    return LookAndFeel_V4::getOptionsForComboBoxPopupMenu(box, label).withStandardItemHeight(30);
}

void LookAndFeel::drawPopupMenuBackground(juce::Graphics& g, int w, int h)
{
    g.fillAll(panel);
    g.setColour(line);
    g.drawRect(0, 0, w, h, 1);
}

juce::Font LookAndFeel::getPopupMenuFont() { return font(14.0f); }

void LookAndFeel::drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                                    bool isHighlighted, bool isTicked, bool, const juce::String& txt, const juce::String&,
                                    const juce::Drawable*, const juce::Colour*)
{
    if (isSeparator) {
        g.setColour(line);
        g.fillRect(area.reduced(10, 0).withHeight(1).withY(area.getCentreY()));
        return;
    }
    auto r = area.toFloat();
    if (isHighlighted && isActive) {
        g.setColour(accentSoft);
        g.fillRect(r);
    }
    auto tick = r.removeFromLeft(26.0f);
    if (isTicked) {
        g.setColour(accent);
        g.fillEllipse(tick.withSizeKeepingCentre(7.0f, 7.0f));
    }
    drawText(g, txt, r.withTrimmedRight(12.0f), getPopupMenuFont(), isActive ? text : sub, juce::Justification::centredLeft);
}

juce::Slider::SliderLayout LookAndFeel::getSliderLayout(juce::Slider& s)
{
    juce::Slider::SliderLayout l;
    l.sliderBounds = s.getLocalBounds();
    return l;
}

void LookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                                   juce::Slider::SliderStyle style, juce::Slider& s)
{
    const bool en = s.isEnabled();
    if (style == juce::Slider::LinearBar) {  // value box ("sel" in the mock-up), drag to change
        const auto r = juce::Rectangle<float>((float) x, (float) y, (float) w, (float) h);
        fillBox(g, r, 6.0f, en ? panel : panel2, line);
        const auto v = s.getTextFromValue(s.getValue());
        if ((bool) s.getProperties().getWithDefault("inkCentre", false)) drawTextInkCentred(g, v, r.reduced(6.0f, 0.0f), font(13.0f), en ? text : sub);
        else drawText(g, v, r.reduced(6.0f, 0.0f), font(13.0f), en ? text : sub);
        return;
    }
    const float cy = (float) y + (float) h * 0.5f;
    const float left = (float) x + 7.0f, right = (float) (x + w) - 7.0f;
    const auto track = juce::Rectangle<float>(left - 7.0f, cy - 3.0f, right - left + 14.0f, 6.0f);
    fillBox(g, track, 3.0f, panel2, line);
    const float px = juce::jlimit(left, right, pos);
    if ((bool) s.getProperties().getWithDefault("bipolar", false)) {
        // a handle with a middle (0): filled from the middle toward the thumb, a tick at the middle
        const float mid = left + (right - left) * (float) s.valueToProportionOfLength(0.0);
        g.setColour(sub);
        g.fillRect(juce::Rectangle<float>(2.0f, 14.0f).withCentre({ std::round(mid), cy }));
        g.setColour(en ? accent : sub);
        if (std::abs(px - mid) >= 0.5f)
            g.fillRoundedRectangle(juce::Rectangle<float>(juce::jmin(px, mid), cy - 4.0f, std::abs(px - mid), 8.0f), 3.0f);
    } else {
        g.setColour(en ? accent : sub);
        g.fillRoundedRectangle(track.withRight(px).expanded(0.0f, 1.0f), 3.0f);
    }
    const auto thumb = juce::Rectangle<float>(14.0f, 14.0f).withCentre({ px, cy });
    g.setColour(panel);
    g.fillEllipse(thumb);
    g.setColour(en ? accent : sub);
    g.drawEllipse(thumb.reduced(1.0f), 2.0f);
}

void LookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end,
                                   juce::Slider& s)
{
    const bool en = s.isEnabled();
    const float size = (float) juce::jmin(w, h);
    const auto c = juce::Rectangle<float>((float) x, (float) y, (float) w, (float) h).getCentre();
    const float k = size / 80.0f;  // mock-up is drawn on an 80 x 80 grid
    const float r = 30.0f * k, sw = 6.0f * k;

    juce::Path bgArc;
    bgArc.addCentredArc(c.x, c.y, r, r, 0.0f, start, end, true);
    g.setColour(line);
    g.strokePath(bgArc, juce::PathStrokeType(sw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const float ang = start + pos * (end - start);
    if (pos > 0.001f) {
        juce::Path valArc;
        valArc.addCentredArc(c.x, c.y, r, r, 0.0f, start, ang, true);
        g.setColour(en ? accent : sub);
        g.strokePath(valArc, juce::PathStrokeType(sw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    const float ri = 19.0f * k;
    g.setColour(panel);
    g.fillEllipse(c.x - ri, c.y - ri, ri * 2, ri * 2);
    g.setColour(line);
    g.drawEllipse(c.x - ri, c.y - ri, ri * 2, ri * 2, 1.5f * k);

    const float pl = 16.0f * k;
    const juce::Point<float> tip(c.x + pl * std::sin(ang), c.y - pl * std::cos(ang));
    g.setColour(en ? text : sub);
    g.drawLine({ c, tip }, 3.0f * k);
    g.fillEllipse(c.x - 1.5f * k, c.y - 1.5f * k, 3.0f * k, 3.0f * k);
}

void LookAndFeel::drawLabel(juce::Graphics& g, juce::Label& l)
{
    if (l.isBeingEdited()) return;
    const auto f = getLabelFont(l);
    const auto c = l.findColour(juce::Label::textColourId).withMultipliedAlpha(l.isEnabled() ? 1.0f : 0.5f);
    const auto just = l.getJustificationType();
    const auto area = l.getBorderSize().subtractedFrom(l.getLocalBounds()).toFloat();
    if (l.getProperties().getWithDefault("multiline", false)) {
        g.setColour(c);
        g.setFont(f);
        g.drawFittedText(l.getText(), area.toNearestInt(), just, 6, 1.0f);
        return;
    }
    drawText(g, l.getText(), area, f, c, just);
}

void LookAndFeel::fillTextEditorBackground(juce::Graphics& g, int w, int h, juce::TextEditor&)
{
    fillBox(g, { 0, 0, (float) w, (float) h }, 6.0f, panel, juce::Colours::transparentBlack);
}

void LookAndFeel::drawTextEditorOutline(juce::Graphics& g, int w, int h, juce::TextEditor&)
{
    g.setColour(line);
    g.drawRoundedRectangle(0.5f, 0.5f, (float) w - 1.0f, (float) h - 1.0f, 6.0f, 1.0f);
}

void LookAndFeel::drawDocumentWindowTitleBar(juce::DocumentWindow& w, juce::Graphics& g, int width, int height, int,
                                             int, const juce::Image*, bool)
{
    g.fillAll(panel2);
    drawText(g, w.getName(), { 12.0f, 0.0f, (float) width - 24.0f, (float) height }, font(13.0f, true), text,
             juce::Justification::centredLeft);
}

}  // namespace sm::theme
