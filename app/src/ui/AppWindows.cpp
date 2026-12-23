#include "ui/AppWindows.h"

namespace sm::ui {

using namespace sm::theme;

AppWindow::AppWindow(const juce::String& name, juce::Component* contentOwned, std::function<void()> onCloseFn)
    : juce::DocumentWindow(name, panel, 0, true), onClose(std::move(onCloseFn))
{
    setUsingNativeTitleBar(false);
    setTitleBarHeight(0);
    setResizable(false, false);
    setDropShadowEnabled(false);
    inner = contentOwned;
    scroller = new juce::Viewport();
    scroller->setScrollBarThickness(10);
    scroller->setScrollBarsShown(false, false, true, false);   // no bars: scrolls by wheel/drag only when clamped
    scroller->setViewedComponent(contentOwned, true);
    setContentOwned(scroller, false);
    setIcon(makeAppIcon(false));
    fitTo({ contentOwned->getWidth(), contentOwned->getHeight() });
}

juce::Rectangle<int> AppWindow::workAreaFor(juce::Rectangle<int> windowBounds)
{
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    const juce::Displays::Display* d = nullptr;
    for (const auto& disp : displays.displays)
        if (disp.logicalBounds.toNearestIntEdges().intersects(windowBounds)) { d = &disp; break; }
    if (d == nullptr) d = displays.getPrimaryDisplay();
    if (testWorkAreaHeight > 0) return { 0, 0, 1280, testWorkAreaHeight };
    return d != nullptr ? d->userBounds.toNearestIntEdges() : juce::Rectangle<int>(0, 0, 1920, 1040);
}

void AppWindow::closeButtonPressed()
{
    if (onClose) onClose();
    else setVisible(false);
}

void AppWindow::fitTo(juce::Point<int> size)
{
    if (inner != nullptr) inner->setSize(size.x, size.y);
    const auto area = workAreaFor(getScreenBounds().withSize(size.x, size.y));
    const int h = juce::jmin(size.y, juce::jmax(200, area.getHeight()));
    if (scroller != nullptr) scroller->setScrollBarsShown(h < size.y, false, true, false);
    setSize(size.x + (h < size.y ? scroller->getScrollBarThickness() : 0), h);
    // grown past the bottom of the screen it is on: move it up (never touch an off-screen test window)
    const auto b = getScreenBounds();
    if (placed && area.intersects(b) && !area.contains(b)) setBounds(b.constrainedWithin(area));
}

void AppWindow::showAndFocus()
{
    if (!placed) {
        centreWithSize(getWidth(), getHeight());
        placed = true;
    }
    setVisible(true);
    setMinimised(false);
    toFront(true);
}

juce::Image makeAppIcon(bool singing, int size)
{
    juce::Image img(juce::Image::ARGB, size, size, true);
    juce::Graphics g(img);
    const float s = (float) size;
    const auto c = singing ? accent : juce::Colour(0xff8f908a);
    g.setColour(c);
    g.fillEllipse(s * 0.06f, s * 0.06f, s * 0.88f, s * 0.88f);
    // simple microphone mark in the middle
    g.setColour(singing ? accentInk : juce::Colour(0xff161715));
    g.fillRoundedRectangle(s * 0.40f, s * 0.22f, s * 0.20f, s * 0.36f, s * 0.10f);
    juce::Path arc;
    arc.addCentredArc(s * 0.5f, s * 0.46f, s * 0.17f, s * 0.17f, 0.0f, juce::MathConstants<float>::pi * 0.5f,
                      juce::MathConstants<float>::pi * 1.5f, true);
    g.strokePath(arc, juce::PathStrokeType(s * 0.06f));
    g.fillRect(s * 0.47f, s * 0.62f, s * 0.06f, s * 0.12f);
    g.fillRect(s * 0.38f, s * 0.73f, s * 0.24f, s * 0.05f);
    return img;
}

void TrayIcon::setMode(bool singing)
{
    singingNow = singing;
    if (lastMode == (int) singing) return;
    lastMode = (int) singing;
    const auto img = makeAppIcon(singing, 32);
    setIconImage(img, img);
    updateTooltip();
}

void TrayIcon::setRecording(bool on)
{
    if (on == recordingNow) return;
    recordingNow = on;
    updateTooltip();
}

void TrayIcon::updateTooltip()
{
    setIconTooltip(K("방구석오인페 · ") + (singingNow ? K("노래 모드") : K("말 모드")) + (recordingNow ? K(" · 녹음 중") : juce::String()));
}

void TrayIcon::mouseDown(const juce::MouseEvent&)
{
    juce::Process::makeForegroundProcess();
    juce::PopupMenu m;
    m.addItem(1, K("열기"));
    m.addSeparator();
    m.addItem(2, K("말 모드"), true, !singingNow);
    m.addItem(3, K("노래 모드"), true, singingNow);
    m.addSeparator();
    m.addItem(5, recordingNow ? K("녹음 멈춤 (녹음 중)") : K("녹음 시작"));
    m.addSeparator();
    m.addItem(4, K("끝내기"));
    m.showMenuAsync(juce::PopupMenu::Options().withMinimumWidth(140), [this](int r) {
        if (r == 5 && onRecord) onRecord();
        if (r == 1 && onOpen) onOpen();
        if (r == 2 && onTalk) onTalk();
        if (r == 3 && onSing) onSing();
        if (r == 4 && onQuit) onQuit();
    });
}

void TrayIcon::mouseDoubleClick(const juce::MouseEvent&)
{
    if (onOpen) onOpen();
}

// ------------------------------------------------------------------ what a view shows (snapshots, tests)
static int charsOf(const juce::String& t) { return t.removeCharacters(" \t\n").length(); }

static void forShown(juce::Component& root, juce::Component& c, const std::function<bool(juce::Component&)>& fn)
{
    if (&c != &root && (!c.isVisible() || c.getWidth() <= 0 || c.getHeight() <= 0)) return;
    if (!fn(c)) return;   // false: the component's own text is counted, its children are its own drawing
    for (auto* child : c.getChildren()) forShown(root, *child, fn);
}

int shownTextChars(juce::Component& root)
{
    int n = 0;
    forShown(root, root, [&n](juce::Component& c) {
        if (auto* t = dynamic_cast<Text*>(&c)) { n += charsOf(t->text()); return false; }
        if (auto* b = dynamic_cast<juce::TextButton*>(&c)) {
            n += charsOf(b->getButtonText()) + charsOf(b->getProperties().getWithDefault("subText", "").toString());
            return false;
        }
        if (auto* h = dynamic_cast<juce::HyperlinkButton*>(&c)) { n += charsOf(h->getButtonText()); return false; }
        if (auto* cb = dynamic_cast<juce::ComboBox*>(&c)) { n += charsOf(cb->getText()); return false; }
        if (auto* l = dynamic_cast<juce::Label*>(&c)) { n += charsOf(l->getText()); return false; }
        if (auto* sg = dynamic_cast<Segmented*>(&c)) {
            for (int i = 0; i < sg->numItems(); ++i) n += charsOf(sg->item(i).text) + charsOf(sg->item(i).small);
            return false;
        }
        if (auto* ch = dynamic_cast<Chip*>(&c)) { n += charsOf(ch->label()); return false; }
        if (auto* d = dynamic_cast<DualLabel*>(&c)) { n += charsOf(d->shownText()); return false; }
        if (auto* p = dynamic_cast<Plate*>(&c)) { n += charsOf(p->heading()); return true; }
        if (auto* hb = dynamic_cast<HeaderBar*>(&c)) { n += charsOf(hb->name()); return true; }
        if (auto* f = dynamic_cast<FoldRow*>(&c)) { n += charsOf(f->shownText()); return false; }
        if (auto* pl = dynamic_cast<Pill*>(&c)) { n += charsOf(pl->shownText()); return false; }
        if (auto* rb = dynamic_cast<RecordButton*>(&c)) { n += charsOf(rb->shownText()); return false; }
        if (auto* fb = dynamic_cast<FieldBox*>(&c)) { n += charsOf(fb->shownText()); return false; }
        if (dynamic_cast<NoteKeys*>(&c) != nullptr) { n += 17; return false; }   // C C# D ... B
        if (auto* sl = dynamic_cast<juce::Slider*>(&c)) {   // value boxes and the auto-tune's bars draw their value
            if (dynamic_cast<ValueBox*>(&c) != nullptr || sl->getSliderStyle() == juce::Slider::LinearBar)
                n += charsOf(sl->getTextFromValue(sl->getValue()));
            return false;
        }
        return true;
    });
    return n;
}

// the ink: pixels that change when the text is taken away
static juce::Rectangle<int> inkBox(juce::Component& c, const std::function<void(bool withText)>& set)
{
    set(true);
    const auto a = c.createComponentSnapshot(c.getLocalBounds(), false, 1.0f);
    set(false);
    const auto b = c.createComponentSnapshot(c.getLocalBounds(), false, 1.0f);
    set(true);
    int l = -1, r = -1, t = -1, bo = -1;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = 0; x < a.getWidth(); ++x) {
            const auto p = a.getPixelAt(x, y), q = b.getPixelAt(x, y);
            const int d = std::abs(p.getRed() - q.getRed()) + std::abs(p.getGreen() - q.getGreen()) + std::abs(p.getBlue() - q.getBlue())
                          + std::abs(p.getAlpha() - q.getAlpha());
            if (d < 60) continue;
            l = l < 0 ? x : juce::jmin(l, x);
            r = juce::jmax(r, x);
            t = t < 0 ? y : juce::jmin(t, y);
            bo = juce::jmax(bo, y);
        }
    if (l < 0) return {};
    return { l, t, r - l + 1, bo - t + 1 };
}

static InkCheck checkOf(const juce::String& what, juce::Rectangle<int> ink, juce::Rectangle<int> box, bool centredX)
{
    InkCheck k;
    k.what = what;
    k.centredX = centredX;
    k.dx = centredX ? ((float) (ink.getX() - box.getX()) - (float) (box.getRight() - ink.getRight())) * 0.5f : 0.0f;
    k.dy = ((float) (ink.getY() - box.getY()) - (float) (box.getBottom() - ink.getBottom())) * 0.5f;
    return k;
}

std::vector<InkCheck> inkChecks(juce::Component& root)
{
    std::vector<InkCheck> out;
    forShown(root, root, [&out](juce::Component& c) {
        if (auto* t = dynamic_cast<Text*>(&c)) {
            const auto txt = t->text();
            if (txt.trim().isEmpty()) return false;
            const auto ink = inkBox(c, [t, txt](bool w) { t->setText(w ? txt : juce::String()); });
            const bool cx = t->isInkCentred() || t->justification().testFlags(juce::Justification::horizontallyCentred);
            if (!ink.isEmpty()) out.push_back(checkOf(txt, ink, c.getLocalBounds(), cx));
            return false;
        }
        if (auto* b = dynamic_cast<juce::TextButton*>(&c)) {
            const auto txt = b->getButtonText();
            if (txt.trim().isEmpty() || b->getProperties().getWithDefault("subText", "").toString().isNotEmpty()) return false;
            const auto ink = inkBox(c, [b, txt](bool w) { b->setButtonText(w ? txt : juce::String()); });
            if (!ink.isEmpty()) out.push_back(checkOf("[" + txt + "]", ink, c.getLocalBounds(), true));
            return false;
        }
        if (auto* ch = dynamic_cast<Chip*>(&c)) {
            const auto keep = ch->labels();
            const auto txt = ch->label();
            const auto ink = inkBox(c, [ch, keep](bool w) {
                if (w) ch->setLabels(keep.first, keep.second);
                else ch->setLabels(" ", " ");
            });
            if (!ink.isEmpty()) out.push_back(checkOf("(" + txt + ")", ink, c.getLocalBounds(), true));
            return false;
        }
        if (auto* sg = dynamic_cast<Segmented*>(&c)) {
            const int n = sg->numItems();
            for (int i = 0; i < n; ++i) {
                const auto item = sg->item(i);
                const auto ink = inkBox(c, [sg, i, item](bool w) { sg->setItemText(i, w ? item.text : juce::String(), w ? item.small : juce::String()); });
                const int x0 = juce::roundToInt((float) c.getWidth() * (float) i / (float) n), x1 = juce::roundToInt((float) c.getWidth() * (float) (i + 1) / (float) n);
                if (!ink.isEmpty()) out.push_back(checkOf("<" + item.text + item.small + ">", ink, { x0, 0, x1 - x0, c.getHeight() }, true));
            }
            return false;
        }
        return dynamic_cast<juce::ComboBox*>(&c) == nullptr && dynamic_cast<juce::Slider*>(&c) == nullptr;
    });
    return out;
}

}  // namespace sm::ui
