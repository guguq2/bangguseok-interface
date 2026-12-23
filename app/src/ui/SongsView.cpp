// SongsView.cpp - (나) 곡 준비: the song list on the left, the chosen song on the right
// (MR file, harmony track, key/scale). Edits are kept in a draft until 저장 (or until another
// song is chosen, which saves them); deleting needs a second click.
#include "ui/Views.h"

namespace sm::ui {

using namespace sm::theme;

static juce::String fitDots(const juce::String& s, const juce::Font& f, float w)
{
    if (textWidth(s, f) <= w) return s;
    int n = s.length();
    while (n > 0 && textWidth(s.substring(0, n) + "...", f) > w) --n;
    return s.substring(0, n).trimEnd() + "...";
}

// ------------------------------------------------------------------ list
void SongsView::SongList::paint(juce::Graphics& g)
{
    const auto fTitle = font(14.0f), fBold = font(14.0f, true), fBadge = font(12.0f);
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& s = rows[i];
        auto r = juce::Rectangle<float>(0.0f, (float) ((int) i * (rowH + gap)), (float) getWidth(), (float) rowH).reduced(0.5f);
        const bool sel = s.id == selected;
        fillBox(g, r, 8.0f, sel ? accentSoft : panel, sel ? accent : line);
        auto in = r.reduced(12.0f, 0.0f);

        // badge: 화음 (accent) / MR만 / 파일 없음
        const bool missing = s.mrMissing();
        const auto badge = missing ? K("파일 없음") : (s.hasHarmony() ? K("화음") : K("MR만"));
        const bool on = !missing && s.hasHarmony();
        const float bw = textWidth(badge, fBadge) + 16.0f;
        auto b = in.removeFromRight(bw).withSizeKeepingCentre(bw, 22.0f);
        fillBox(g, b, 11.0f, on ? accent : panel2, on ? accent : line);
        drawText(g, badge, b, fBadge, on ? accentInk : (missing ? juce::Colour(0xffe0b050) : sub));
        in.removeFromRight(8.0f);

        const auto& f = s.id == current ? fBold : fTitle;
        drawText(g, fitDots(s.title, f, in.getWidth()), in, f, text, juce::Justification::centredLeft);
    }
}

void SongsView::SongList::mouseDown(const juce::MouseEvent& e)
{
    const int i = e.y / (rowH + gap);
    if (i >= 0 && i < (int) rows.size() && e.y - i * (rowH + gap) < rowH && onSelect) onSelect(rows[(size_t) i].id);
}

// ------------------------------------------------------------------
SongsView::SongsView(Controller& c) : ctl(c)
{
    addAndMakeVisible(header);
    addAndMakeVisible(listView);
    listView.setViewedComponent(&list, false);
    listView.setScrollBarsShown(true, false);
    listView.setScrollBarThickness(8);
    list.onSelect = [this](const juce::String& id) { select(id); };
    addAndMakeVisible(addBtn);
    addBtn.onClick = [this] { addSong(); };

    plate.setHeading(K("곡이 없습니다"));
    addAndMakeVisible(plate);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &mrL, &hL, &keyL, &mrBox, &hBox, &keyBox, &mrBtn, &hBtn, &saveBtn,
                                       &useBtn, &delBtn })
        addAndMakeVisible(comp);
    addChildComponent(hClear);
    addAndMakeVisible(shiftL);
    addAndMakeVisible(shiftResult);
    shift.addTo(*this);
    shift.onStep = [this](int d) {
        if (!hasDraft) return;
        draft.keyShift = Song::clampKeyShift(draft.keyShift + d);
        ctl.setSongKeyShift(draft.id, draft.keyShift);   // saved right away; moves the playing song if it is this one
        refreshShift();
    };

    fillKeyScaleBox(keyBox);
    keyBox.onChange = [this] {
        if (!hasDraft) return;
        keyScaleFromId(keyBox.getSelectedId(), draft.key, draft.scale);
        dirty = true;
        showDraft();
    };
    mrBtn.onClick = [this] { chooseFile(false); };
    hBtn.onClick = [this] { chooseFile(true); };
    hClear.onClick = [this] {
        draft.harmonyFile = {};
        dirty = true;
        showDraft();
    };
    saveBtn.onClick = [this] { commit(); };
    useBtn.onClick = [this] {
        if (!hasDraft) return;
        commit();
        ctl.selectSong(draft.id);
    };
    makePrimary(useBtn);
    delBtn.onClick = [this] {
        if (!hasDraft) return;
        if (deleteArmed == 0) {   // first click: ask once, on the button itself
            deleteArmed = 30;     // 3 s
            delBtn.setButtonText(K("한 번 더 누르면 삭제"));
            resized();
            startTimer(100);
            return;
        }
        deleteArmed = 0;
        stopTimer();
        delBtn.setButtonText(K("삭제"));
        const auto id = draft.id;
        hasDraft = false;
        dirty = false;
        ctl.removeSong(id);   // the list file entry only; the sound files are never touched
        reloadList();
        resized();
    };

    ctl.addChangeListener(this);
    reloadList();
}

SongsView::~SongsView()
{
    ctl.removeChangeListener(this);
    commit();
}

void SongsView::timerCallback()
{
    if (deleteArmed > 0 && --deleteArmed == 0) {
        stopTimer();
        delBtn.setButtonText(K("삭제"));
        resized();
    }
}

void SongsView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    // the list may have changed elsewhere (the main window picks songs); keep the draft
    list.rows = ctl.songs().songs;
    list.current = ctl.settings().currentSongId;
    list.repaint();
    // the main window may have moved this song's key
    if (hasDraft)
        if (const auto* s = ctl.songs().find(draft.id)) draft.keyShift = s->keyShift;
    refreshShift();
}

void SongsView::refreshShift()
{
    shift.set(hasDraft ? draft.keyShift : 0, hasDraft);
    if (!hasDraft) { shiftResult.setText({}); return; }
    const bool inUse = draft.id == ctl.settings().currentSongId;   // only the song in use is being moved
    const bool busy = inUse && ctl.keyShiftBusy(), refused = inUse && ctl.keyShiftRefused();
    const auto key = keyShiftResult(draft.key, draft.scale, draft.keyShift);
    shift.minus.setTooltip(key);
    shift.plus.setTooltip(key);
    // 심플: the resulting key is in the buttons' tooltip; "키 바꾸는 중" / too long still show
    shiftResult.setText(simpleView(ctl) && !busy && !refused ? juce::String() : keyShiftStatus(draft, busy, refused));
}

void SongsView::reloadList()
{
    list.rows = ctl.songs().songs;
    list.current = ctl.settings().currentSongId;
    if (!hasDraft || ctl.songs().find(draft.id) == nullptr) {
        hasDraft = false;
        dirty = false;
        juce::String pick = ctl.settings().currentSongId;
        if (ctl.songs().find(pick) == nullptr && !list.rows.empty()) pick = list.rows.front().id;
        if (const auto* s = ctl.songs().find(pick)) {
            draft = *s;
            hasDraft = true;
        }
    }
    list.selected = hasDraft ? draft.id : juce::String();
    list.setSize(listView.getMaximumVisibleWidth() > 0 ? listView.getMaximumVisibleWidth() : 200,
                 juce::jmax(1, (int) list.rows.size() * (SongList::rowH + SongList::gap) - SongList::gap));
    list.repaint();
    showDraft();
}

void SongsView::select(const juce::String& id)
{
    if (hasDraft && id == draft.id) return;
    commit();   // keep what was changed on the previous song
    if (const auto* s = ctl.songs().find(id)) {
        draft = *s;
        hasDraft = true;
        dirty = false;
    }
    reloadList();
}

void SongsView::showDraft()
{
    const bool en = hasDraft;
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &mrBox, &hBox, &keyBox, &mrBtn, &hBtn, &useBtn, &delBtn })
        comp->setEnabled(en);
    if (!en) {
        plate.setHeading(K("곡이 없습니다"));
        mrBox.set(K("곡 추가로 MR 파일을 고르세요"));
        hBox.set("-");
        keyBox.setSelectedId(0, juce::dontSendNotification);
        hClear.setVisible(false);
        saveBtn.setEnabled(false);
        makePrimary(saveBtn, false);
        refreshShift();
        return;
    }
    plate.setHeading(draft.title);
    const auto name = [](const juce::String& path) { return juce::File(path).getFileName(); };
    if (draft.mrMissing()) mrBox.set(K("없음: ") + name(draft.mrFile), true);
    else mrBox.set(name(draft.mrFile));
    if (!draft.hasHarmony()) hBox.set(K("없음 (MR만)"));
    else if (draft.harmonyMissing()) hBox.set(K("없음: ") + name(draft.harmonyFile), true);
    else hBox.set(name(draft.harmonyFile));
    keyBox.setSelectedId(keyScaleId(draft.key, draft.scale), juce::dontSendNotification);
    const bool showClear = draft.hasHarmony();
    if (hClear.isVisible() != showClear) {
        hClear.setVisible(showClear);
        resized();
    }
    saveBtn.setEnabled(dirty);
    makePrimary(saveBtn, dirty);
    useBtn.setEnabled(!draft.mrMissing());
    refreshShift();
}

void SongsView::commit()
{
    if (!hasDraft || !dirty) return;
    if (auto* s = ctl.songs().find(draft.id)) {
        *s = draft;
        dirty = false;
        ctl.songEdited(draft.id);   // saves songs.json; reloads the player if this song is in use
    }
    list.rows = ctl.songs().songs;
    list.repaint();
    showDraft();
}

void SongsView::chooseFile(bool harmonyTrack)
{
    if (!hasDraft) return;
    const juce::File start(harmonyTrack && draft.hasHarmony() ? draft.harmonyFile : draft.mrFile);
    chooser = std::make_unique<juce::FileChooser>(harmonyTrack ? K("화음 트랙 고르기") : K("MR 파일 고르기"), start, "*.wav;*.mp3;*.flac");
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                         [this, harmonyTrack](const juce::FileChooser& fc) {
                             const auto f = fc.getResult();
                             if (!f.existsAsFile() || !hasDraft) return;
                             if (harmonyTrack) {
                                 draft.harmonyFile = f.getFullPathName();
                             } else {
                                 // the title followed the old file name: follow the new one
                                 if (draft.title == juce::File(draft.mrFile).getFileNameWithoutExtension())
                                     draft.title = f.getFileNameWithoutExtension();
                                 draft.mrFile = f.getFullPathName();
                             }
                             dirty = true;
                             showDraft();
                         });
}

void SongsView::addSong()
{
    chooser = std::make_unique<juce::FileChooser>(K("새 곡의 MR 파일"), juce::File(ctl.settings().lastMrFile), "*.wav;*.mp3;*.flac");
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                         [this](const juce::FileChooser& fc) {
                             const auto f = fc.getResult();
                             if (!f.existsAsFile()) return;
                             commit();
                             draft = ctl.songs().add(f);
                             hasDraft = true;
                             dirty = false;
                             ctl.saveSongs();
                             ctl.sendChangeMessage();
                             reloadList();
                         });
}

void SongsView::paint(juce::Graphics& g) { g.fillAll(panel); }

void SongsView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);

    // left: list + 곡 추가 (as tall as the plate)
    auto left = r.removeFromLeft(200);
    r.removeFromLeft(12);
    addBtn.setBounds(left.removeFromBottom(34));
    left.removeFromBottom(6);
    listView.setBounds(left);
    list.setSize(listView.getMaximumVisibleWidth(), list.getHeight());

    // right: the song
    plate.setBounds(r);
    auto c = plate.getBounds().reduced(Plate::pad);
    c.removeFromTop(Plate::headingH);
    const int labelW = 56, btnW = 72, gap = 10;
    auto field = [&](Text& l, juce::Component& box, juce::Component& btn, juce::Component* extra) {
        auto row = c.removeFromTop(34);
        c.removeFromTop(gap);
        l.setBounds(row.removeFromLeft(labelW));
        btn.setBounds(row.removeFromRight(btnW));
        row.removeFromRight(gap);
        if (extra != nullptr && extra->isVisible()) {
            extra->setBounds(row.removeFromRight(52));
            row.removeFromRight(gap);
        }
        box.setBounds(row);
    };
    field(mrL, mrBox, mrBtn, nullptr);
    field(hL, hBox, hBtn, &hClear);
    field(keyL, keyBox, saveBtn, nullptr);
    {   // 키 조절: [−] value [+] at the boxes' start, the resulting key after it
        auto row = c.removeFromTop(34);
        c.removeFromTop(gap);
        shiftL.setBounds(row.removeFromLeft(labelW));
        shift.layout(row, 34);
        row.removeFromLeft(gap);
        shiftResult.setBounds(row);
    }
    c.removeFromTop(16 - gap);
    const int useW = 104, delW = deleteArmed > 0 ? 150 : 72;
    auto row = c.removeFromTop(34).withSizeKeepingCentre(useW + gap + delW, 34);
    useBtn.setBounds(row.removeFromLeft(useW));
    row.removeFromLeft(gap);
    delBtn.setBounds(row);
}

}  // namespace sm::ui
