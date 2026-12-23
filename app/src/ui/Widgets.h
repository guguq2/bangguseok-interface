// Widgets.h - small custom components drawn to match the mock-up.
#pragma once

#include "ui/Theme.h"

#include <array>
#include <functional>

namespace sm::ui {

// rounded group ("plate") with an optional small centred heading
class Plate : public juce::Component {
public:
    explicit Plate(juce::String heading = {}) : title(std::move(heading)) {}
    void setHeading(const juce::String& h) { title = h; repaint(); }
    const juce::String& heading() const { return title; }
    juce::Rectangle<int> content() const;  // area below the heading, inside the padding
    void paint(juce::Graphics& g) override;
    static constexpr int pad = 16, headingH = 26;

private:
    juce::String title;
};

// window title strip (the windows are borderless, as in the mock-up): bold name on the
// left, an optional component and a close button on the right; drag it to move the window
class HeaderBar : public juce::Component {
public:
    explicit HeaderBar(juce::String name);
    void setRight(juce::Component* c) { right = c; if (c) addAndMakeVisible(c); resized(); }
    void setStatus(const juce::String& s) { status = s; repaint(); }
    const juce::String& name() const { return title; }
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    static constexpr int height = 40;

private:
    struct CloseButton : public juce::Button {
        CloseButton() : juce::Button("close") {}
        void paintButton(juce::Graphics& g, bool over, bool down) override;
    };
    juce::String title, status;
    juce::Component* right = nullptr;
    CloseButton closeBtn;
    juce::ComponentDragger dragger;
};

// two-way switch: big (말 | 노래) or small (간단 | 자세히)
class Segmented : public juce::Component {
public:
    struct Item { juce::String text, small; bool enabled = true; };
    Segmented(std::vector<Item> items, bool big);
    void setSelected(int i, bool notify = false);
    int selected() const { return sel; }
    void setItemText(int i, const juce::String& t, const juce::String& small);
    int numItems() const { return (int) items.size(); }
    const Item& item(int i) const { return items[(size_t) i]; }
    std::function<void(int)> onChange;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    std::vector<Item> items;
    bool big;
    int sel = 0;
};

// horizontal bar: level meter or song progress (clickable when onSeek is set)
class Bar : public juce::Component, public juce::SettableTooltipClient {
public:
    void setValue(float v01) { if (std::abs(v01 - value) > 0.001f) { value = v01; repaint(); } }
    std::function<void(float)> onSeek;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;

private:
    float value = 0.0f;
};

// thin level meter: -60 ... 0 dBFS, a small red block at the right end while "clipped"
class LevelMeter : public juce::Component, public juce::SettableTooltipClient {
public:
    void set(float linearPeak, bool clipped)
    {
        const float db = linearPeak > 1.0e-6f ? 20.0f * std::log10(linearPeak) : -100.0f;
        const float v = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        if (std::abs(v - value) > 0.002f || clipped != clip) { value = v; clip = clipped; repaint(); }
    }
    void paint(juce::Graphics& g) override;

private:
    float value = 0.0f;
    bool clip = false;
};

// plain text in a fixed box, drawn with equal space above/below
class Text : public juce::Component {
public:
    Text(juce::String t = {}, float px = 14.0f, bool bold = false, juce::Colour c = theme::text,
         juce::Justification j = juce::Justification::centred)
        : txt(std::move(t)), size(px), isBold(bold), colour(c), just(j) { setInterceptsMouseClicks(false, false); }
    void setText(const juce::String& t) { if (t != txt) { txt = t; repaint(); } }
    const juce::String& text() const { return txt; }
    void setColour(juce::Colour c) { if (c != colour) { colour = c; repaint(); } }
    void setEllipsis(bool on) { dots = on; repaint(); }   // cut with "..." instead of squeezing
    void setJustification(juce::Justification j) { just = j; repaint(); }
    void setFontPx(float px) { size = px; repaint(); }
    juce::Justification justification() const { return just; }
    bool isInkCentred() const { return inkCentred; }
    void setInkCentred(bool on) { inkCentred = on; repaint(); }   // centre the drawn ink itself (both ways)
    void paint(juce::Graphics& g) override;

private:
    juce::String txt;
    float size;
    bool isBold;
    juce::Colour colour;
    juce::Justification just;
    bool dots = false;
    bool inkCentred = false;
};

// record button, chip-shaped: idle "● 녹음", recording "● 0:42" with a red outline
class RecordButton : public juce::Component, public juce::SettableTooltipClient {
public:
    RecordButton() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    void set(bool recording, const juce::String& label)
    {
        if (recording != rec || label != txt) { rec = recording; txt = label; repaint(); }
    }
    std::function<void()> onClick;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent&) override { if (isEnabled() && onClick) onClick(); }
    const juce::String& shownText() const { return txt; }
    static inline const juce::Colour red { 0xffe0564f };

private:
    bool rec = false;
    juce::String txt;
};

// Korean label (big) + original word (small) as one centred block
class DualLabel : public juce::Component {
public:
    DualLabel(juce::String ko, juce::String en, juce::Justification j = juce::Justification::centred, float koPx = 14.0f)
        : k(std::move(ko)), e(std::move(en)), just(j), px(koPx) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics& g) override
    {
        theme::drawDualLabel(g, k, small ? e : juce::String(), getLocalBounds().toFloat(), just, px, 11.0f, isEnabled());
    }
    void setShowSmall(bool on) { if (on != small) { small = on; repaint(); } }   // 심플: the Korean line only
    juce::String shownText() const { return small ? k + e : k; }

private:
    juce::String k, e;
    juce::Justification just;
    float px;
    bool small = true;
};

// value pill ("25", "0.0")
class Pill : public juce::Component {
public:
    void setText(const juce::String& t) { if (t != txt) { txt = t; repaint(); } }
    const juce::String& shownText() const { return txt; }
    void paint(juce::Graphics& g) override;

private:
    juce::String txt;
};

// small rounded status badge (완료 / 대기 / 2차)
class Badge : public juce::Component {
public:
    void set(const juce::String& t, bool on) { txt = t; active = on; repaint(); }
    void paint(juce::Graphics& g) override;

private:
    juce::String txt;
    bool active = false;
};

// on/off chip ("켜짐" / "꺼짐")
class Chip : public juce::Component {
public:
    void setOn(bool on) { state = on; repaint(); }
    bool isOn() const { return state; }
    // a mute switch: the same word both ways, lit in its own colour while on
    void setLabels(juce::String onText, juce::String offText) { onLabel = std::move(onText); offLabel = std::move(offText); repaint(); }
    void setOnColour(juce::Colour c) { onColour = c; hasOnColour = true; repaint(); }
    std::pair<juce::String, juce::String> labels() const { return { onLabel, offLabel }; }
    juce::String label() const
    {
        return state ? (onLabel.isNotEmpty() ? onLabel : juce::String::fromUTF8("켜짐")) : (offLabel.isNotEmpty() ? offLabel : juce::String::fromUTF8("꺼짐"));
    }
    std::function<void(bool)> onChange;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    bool state = false;
    juce::String onLabel, offLabel;
    juce::Colour onColour;
    bool hasOnColour = false;
};

// a row that opens / closes more rows below it: title on the left, short status and an
// arrow on the right, a thin line above
class FoldRow : public juce::Component {
public:
    explicit FoldRow(juce::String t) : title(std::move(t)) {}
    void setOpen(bool o) { if (o != open) { open = o; repaint(); } }
    bool isOpen() const { return open; }
    void setStatus(const juce::String& s) { if (s != status) { status = s; repaint(); } }
    juce::String shownText() const { return title + status; }
    std::function<void(bool)> onToggle;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    juce::String title, status;
    bool open = false;
};

// read-only value box (a file name): one line, cut with "..." when too long
class FieldBox : public juce::Component {
public:
    void set(const juce::String& t, bool warn = false) { if (t != txt || warn != warning) { txt = t; warning = warn; repaint(); } }
    void setKeepEnd(bool on) { keepEnd = on; repaint(); }   // folders: cut the start ("...\last folder")
    const juce::String& shownText() const { return txt; }
    void paint(juce::Graphics& g) override;

private:
    juce::String txt;
    bool warning = false, keepEnd = false;
};

// 12 note buttons laid out like a keyboard (simple view)
class NoteKeys : public juce::Component {
public:
    void setEnabledNotes(const std::array<bool, 12>& e) { notes = e; repaint(); }
    void setCurrent(int pitchClass) { if (pitchClass != current) { current = pitchClass; repaint(); } }
    std::function<void(int pc)> onToggle;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    static constexpr int preferredHeight = 94;

private:
    juce::Rectangle<float> keyRect(int pc) const;
    std::array<bool, 12> notes {};
    int current = -1;
};

// piano (detailed view): 3 octaves, shows the current note; clicking removes notes
class Piano : public juce::Component {
public:
    void setEnabledNotes(const std::array<bool, 12>& e) { notes = e; repaint(); }
    void setCurrentMidi(int m) { if (m != currentMidi) { currentMidi = m; repaint(); } }
    void setLowestMidi(int m) { lowest = m; repaint(); }
    std::function<void(int pc, bool down)> onKey;  // down=true press, false release
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

private:
    int hit(juce::Point<float> p) const;
    juce::Rectangle<float> whiteRect(int whiteIndex) const;
    std::array<bool, 12> notes {};
    int currentMidi = -1, lowest = 48, pressedPc = -1;
};

// the round pitch display: note name + cents scale -100 ... +100
class TuneRing : public juce::Component {
public:
    void setReading(bool voiced, int midi, float cents);
    void paint(juce::Graphics& g) override;

private:
    bool hasNote = false;
    int note = -1;
    float centsOff = 0.0f;
};

juce::String noteName(int pitchClass);

}  // namespace sm::ui
