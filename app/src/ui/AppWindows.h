// AppWindows.h - borderless top-level window around a view (the view draws its own title
// strip, as in the mock-up), plus the tray icon.
#pragma once

#include "ui/Views.h"

#include <juce_gui_extra/juce_gui_extra.h>

namespace sm::ui {

class AppWindow : public juce::DocumentWindow {
public:
    AppWindow(const juce::String& name, juce::Component* contentOwned, std::function<void()> onCloseFn = {});
    void closeButtonPressed() override;
    juce::BorderSize<int> getBorderThickness() const override { return {}; }
    juce::BorderSize<int> getContentComponentBorder() const override { return {}; }
    void showAndFocus();
    // Sizes the view; the window never gets taller than the screen's work area (the view then
    // scrolls inside it) and is moved back inside the work area when it grows past the bottom.
    void fitTo(juce::Point<int> size);
    juce::Component* view() const { return inner; }
    // the screen area a window of this size may use (taskbar excluded)
    static juce::Rectangle<int> workAreaFor(juce::Rectangle<int> windowBounds);
    static inline int testWorkAreaHeight = 0;   // --devicetest shell --work-height N: pretend a small screen

private:
    std::function<void()> onClose;
    bool placed = false;
    juce::Component* inner = nullptr;   // owned by the viewport
    juce::Viewport* scroller = nullptr; // owned by the window
};

juce::Image makeAppIcon(bool singing, int size = 32);

// --snapshot and tests: what a view shows. Characters (no spaces) of every visible text: labels, buttons, list
// boxes, switches, headings, value boxes (graph scales and the song list's rows are not counted).
int shownTextChars(juce::Component& root);
// Rendered ink of each visible centred text against its box: dx (left/right, centred texts only) and dy
// (above/below, every text) in px. The ink is the difference between the box drawn with and without its text.
struct InkCheck {
    juce::String what;
    float dx = 0.0f, dy = 0.0f;
    bool centredX = true;
};
std::vector<InkCheck> inkChecks(juce::Component& root);

class TrayIcon : public juce::SystemTrayIconComponent {
public:
    std::function<void()> onOpen, onSing, onTalk, onQuit, onRecord;
    void setMode(bool singing);
    void setRecording(bool on);   // tooltip says "녹음 중", the menu item says start / stop
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

private:
    void updateTooltip();
    int lastMode = -1;
    bool singingNow = false, recordingNow = false;
};

}  // namespace sm::ui
