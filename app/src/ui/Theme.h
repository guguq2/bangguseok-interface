// Theme.h - colours, fonts and the LookAndFeel that follow the plan's mock-up
// (neutral dark background, one teal accent, flat: no gradient, gloss or shadow).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace sm::theme {

// dark palette from docs/기획서.html (prefers-color-scheme: dark)
inline const juce::Colour bg { 0xff161715 };
inline const juce::Colour panel { 0xff202220 };
inline const juce::Colour panel2 { 0xff2a2c29 };
inline const juce::Colour line { 0xff3a3d39 };
inline const juce::Colour text { 0xffecece8 };
inline const juce::Colour sub { 0xffa4a49d };
inline const juce::Colour accent { 0xff4fb3a3 };
inline const juce::Colour accentInk { 0xff0f1a18 };
inline const juce::Colour accentSoft { 0xff25403b };

inline const char* fontName = "Malgun Gothic";  // 맑은 고딕

juce::Font font(float px, bool bold = false);

// Draws one line of text so the Hangul/Latin ink box sits in the vertical middle of `area`
// (equal space above and below), with the given horizontal justification.
void drawText(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, const juce::Font& f,
              juce::Colour c, juce::Justification hj = juce::Justification::centred);
float textWidth(const juce::String& s, const juce::Font& f);
// Draws one line of text with its own ink box in the middle of `area` (both ways): for short boxed
// values whose glyphs are lopsided (a "Q" tail, a narrow last letter).
void drawTextInkCentred(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, const juce::Font& f,
                        juce::Colour c);

// two-line label: big Korean + small original-language line, centred as one block
void drawDualLabel(juce::Graphics& g, const juce::String& ko, const juce::String& en, juce::Rectangle<float> area,
                   juce::Justification hj = juce::Justification::centred, float koPx = 14.0f, float enPx = 11.0f,
                   bool enabled = true);

void fillBox(juce::Graphics& g, juce::Rectangle<float> r, float radius, juce::Colour fill, juce::Colour border);

class LookAndFeel : public juce::LookAndFeel_V4 {
public:
    LookAndFeel();

    void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
    void drawButtonText(juce::Graphics&, juce::TextButton&, bool over, bool down) override;
    juce::Font getTextButtonFont(juce::TextButton&, int) override;

    void drawComboBox(juce::Graphics&, int w, int h, bool down, int bx, int by, int bw, int bh, juce::ComboBox&) override;
    juce::Font getComboBoxFont(juce::ComboBox&) override;
    void positionComboBoxText(juce::ComboBox&, juce::Label&) override;
    juce::PopupMenu::Options getOptionsForComboBoxPopupMenu(juce::ComboBox&, juce::Label&) override;

    void drawPopupMenuBackground(juce::Graphics&, int w, int h) override;
    void drawPopupMenuItem(juce::Graphics&, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                           bool isHighlighted, bool isTicked, bool hasSubMenu, const juce::String& text,
                           const juce::String& shortcutKeyText, const juce::Drawable* icon,
                           const juce::Colour* textColour) override;
    juce::Font getPopupMenuFont() override;

    void drawLinearSlider(juce::Graphics&, int x, int y, int w, int h, float pos, float minPos, float maxPos,
                          juce::Slider::SliderStyle, juce::Slider&) override;
    void drawRotarySlider(juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end,
                          juce::Slider&) override;
    juce::Slider::SliderLayout getSliderLayout(juce::Slider&) override;

    void drawLabel(juce::Graphics&, juce::Label&) override;
    void fillTextEditorBackground(juce::Graphics&, int w, int h, juce::TextEditor&) override;
    void drawTextEditorOutline(juce::Graphics&, int w, int h, juce::TextEditor&) override;

    void drawDocumentWindowTitleBar(juce::DocumentWindow&, juce::Graphics&, int w, int h, int titleSpaceX,
                                    int titleSpaceW, const juce::Image* icon, bool drawTitleTextOnLeft) override;
};

}  // namespace sm::theme
