#include "ui/Views.h"

#include "platform/Hotkeys.h"

namespace sm::ui {

using namespace sm::theme;

static const int kMods[] = { 0, 2, 1, 4, 6, 3, 5 };

static void fillMods(juce::ComboBox& b)
{
    b.addItem(K("없음"), 1);
    b.addItem("Ctrl", 2);
    b.addItem("Alt", 3);
    b.addItem("Shift", 4);
    b.addItem("Ctrl+Shift", 5);
    b.addItem("Ctrl+Alt", 6);
    b.addItem("Alt+Shift", 7);
}

static int modsToId(int m)
{
    for (int i = 0; i < 7; ++i) if (kMods[i] == m) return i + 1;
    return 1;
}

SettingsView::SettingsView(Controller& c, std::function<juce::String()> applyHotkeys)
    : ctl(c), applyKeys(std::move(applyHotkeys))
{
    for (auto* p : { &devPlate, &soundPlate, &keyPlate, &recPlate }) addAndMakeVisible(p);
    addAndMakeVisible(header);
    for (juce::Component* comp : std::initializer_list<juce::Component*> {
             &micL, &listenHead, &sendHead, &capL, &bufL, &micBox, &capBox, &bufVal, &sendNote, &devStatus, &detailBtn,
             &gateL, &gate, &gateVal, &singL, &talkL, &singMod,
             &singKey, &talkMod, &talkKey, &keyStatus, &recKeyL, &recMod, &recKey,
             &folderL, &folderBox, &folderChange, &folderOpen, &stemsL, &stemsChip, &stemsNote })
        addAndMakeVisible(comp);

    // ---- 소리 길: A1 · A2 · B1 columns, one row per source
    for (auto& l : rowL) addAndMakeVisible(l);
    for (int b = 0; b < kRouteBuses; ++b) {
        addAndMakeVisible(busHead[b]);
        addAndMakeVisible(busRowL[b]);
        addAndMakeVisible(busBox[b]);
        addAndMakeVisible(busMeter[b]);
        addAndMakeVisible(busMuteChip[b]);
        busBox[b].onChange = [this, b] { if (!filling) applyDevices(b); };
        busMuteChip[b].setLabels(K("음소거"), K("음소거"));
        busMuteChip[b].setOnColour(juce::Colour(0xffd0453b));
        busMuteChip[b].onChange = [this, b](bool on) {
            if (filling) return;
            route::setBusMute(ctl.settings(), b, on);
            ctl.settingsChanged();
        };
        for (int r = 0; r < kRows; ++r) {
            const int src = r == 0 ? SrcVoice : (r == 1 ? SrcMr : SrcProg);
            auto& chip = cellChip[r][b];
            auto& val = cellVal[r][b];
            addAndMakeVisible(chip);
            addAndMakeVisible(val);
            chip.onChange = [this, r, b, src](bool on) {
                if (filling) return;
                auto& st = ctl.settings();
                if (r == 1) route::setMrRowOn(st, b, on);
                else route::setCellOn(st, src, b, on);
                ctl.settingsChanged();
            };
            const double lo = route::cellMinDb(src, b), hi = route::cellMaxDb(src, b);
            val.setRange(lo, hi, 0.1);
            val.textFromValueFunction = [lo](double v) { return cellDbText(v, lo); };
            val.valueFromTextFunction = [lo](const juce::String& t) {
                const auto c = t.replace(juce::String::fromUTF8("\xe2\x88\x92"), "-").retainCharacters("-+.0123456789");
                return c.isEmpty() ? lo : c.getDoubleValue();
            };
            {   // double-click: the cell's first-run level
                AppSettings d;
                route::migrateFromLegacy(d);
                val.setDoubleClickReturnValue(true, juce::Decibels::gainToDecibels((double) route::cellGain(d, src, b), lo));
            }
            val.onValueChange = [this, r, b, src, lo, &val] {
                if (filling) return;
                const double db = val.getValue();
                const float g = (lo <= -59.9 && db <= lo + 0.05) ? 0.0f : (float) juce::Decibels::decibelsToGain(db);
                auto& st = ctl.settings();
                if (r == 1) route::setMrRowGain(st, b, g);
                else route::setCellGain(st, src, b, g);
                ctl.settingsChanged();
            };
        }
    }
    // 심플: the bus master as a plain slider (the same value 소리 길 자세히 shows in dB)
    addChildComponent(volL);
    for (int b = 0; b < kRouteBuses; ++b) {
        auto& v = busVol[b];
        styleSlider(v);
        v.setRange(-60.0, 6.0, 0.1);
        v.setDoubleClickReturnValue(true, 0.0);
        addChildComponent(v);
        v.onValueChange = [this, b] {
            if (filling) return;
            const double db = busVol[b].getValue();
            route::setBusGain(ctl.settings(), b, db <= -59.95 ? 0.0f : (float) juce::Decibels::decibelsToGain(db));
            ctl.settingsChanged();
        };
    }
    detailBtn.onClick = [this] { if (onOpenRouting) onOpenRouting(); };
    detailBtn.getProperties().set("fontPx", 13.0);
    detailBtn.getProperties().set("radius", 6.0);

    // ---- recording
    folderBox.setKeepEnd(true);
    folderChange.onClick = [this] {
        chooser = std::make_unique<juce::FileChooser>(K("녹음 폴더 고르기"), ctl.recordFolder());
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                             [this](const juce::FileChooser& fc) {
                                 const auto f = fc.getResult();
                                 if (f == juce::File()) return;
                                 ctl.settings().recordFolder = f.getFullPathName();
                                 folderBox.set(f.getFullPathName());
                                 ctl.settingsChanged();
                             });
    };
    folderOpen.onClick = [this] {
        const auto f = ctl.recordFolder();
        if (f.isDirectory() || f.createDirectory()) f.startAsProcess();
    };
    stemsChip.onChange = [this](bool on) {
        if (filling) return;
        ctl.settings().recordStems = on;
        ctl.settingsChanged();
    };

    for (auto* b : { &micBox, &capBox })
        b->onChange = [this] { if (!filling) applyDevices(); };

    styleSlider(gate);
    gate.setRange(-80, -20, 1);
    gate.onValueChange = [this] {
        if (filling) return;
        ctl.settings().gateThresholdDb = (float) gate.getValue();
        gateVal.setText(juce::String((int) gate.getValue()) + " dB");
        ctl.settingsChanged();
    };

    fillMods(singMod);
    fillMods(talkMod);
    fillMods(recMod);
    const auto choices = Hotkeys::keyChoices();
    for (int i = 0; i < choices.size(); ++i) {
        singKey.addItem(choices[i], i + 1);
        talkKey.addItem(choices[i], i + 1);
        recKey.addItem(choices[i], i + 1);
    }
    auto applyHot = [this] {
        if (filling) return;
        auto& s = ctl.settings();
        s.singKey = { Hotkeys::keyChoiceToVk(singKey.getSelectedId() - 1), kMods[juce::jlimit(0, 6, singMod.getSelectedId() - 1)] };
        s.talkKey = { Hotkeys::keyChoiceToVk(talkKey.getSelectedId() - 1), kMods[juce::jlimit(0, 6, talkMod.getSelectedId() - 1)] };
        s.recordKey = { Hotkeys::keyChoiceToVk(recKey.getSelectedId() - 1), kMods[juce::jlimit(0, 6, recMod.getSelectedId() - 1)] };
        const auto problem = applyKeys ? applyKeys() : juce::String();
        keyStatus.setText(problem.isNotEmpty() ? problem : K("게임 중에도 동작합니다"));
        ctl.settingsChanged();
    };
    for (auto* b : { &singMod, &singKey, &talkMod, &talkKey, &recMod, &recKey }) b->onChange = applyHot;
    for (auto* b : { &folderChange, &folderOpen }) {
        b->getProperties().set("fontPx", 13.0);
        b->getProperties().set("radius", 6.0);
    }

    reload();
    ctl.addChangeListener(this);
    timerCallback();  // fill the status line right away
    applyViewMode();
    startTimerHz(2);
}

void SettingsView::applyViewMode()
{
    simple = simpleView(ctl);
    const bool adv = !simple;
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &listenHead, &sendHead, &devStatus, &detailBtn, &capL, &capBox, &bufL,
                                       &bufVal, &soundPlate, &gateL, &gate, &gateVal, &stemsL, &stemsChip, &stemsNote })
        comp->setVisible(adv);
    for (int b = 0; b < kRouteBuses; ++b) {
        busMeter[b].setVisible(adv);
        busVol[b].setVisible(simple);
        // 심플 has no headings above the rows: the row says what the bus is for ("A1 듣기", "B1 보내기")
        busRowL[b].setText(simple ? route::busName(b) : juce::String(route::busId(b)));
        busHead[b].setJustification(simple ? juce::Justification::centred : juce::Justification::centredLeft);
        busHead[b].setInkCentred(simple);   // "A1": the drawn ink in the middle of its column, not the advance box
        for (int r = 0; r < kRows; ++r) cellVal[r][b].setVisible(adv);
    }
    volL.setVisible(simple);
    addChildComponent(gateState);
    addChildComponent(stemsState);
    fillMatrix();
    updateSimpleRows();
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
    repaint();
}

void SettingsView::updateSimpleRows()
{
    // a warning (yellow) or a key problem: shown in 심플 too, on its own line
    const bool warn = sendNote.text().isNotEmpty() && noteIsWarning;
    const bool keyNote = ctl.hotkeyProblem.isNotEmpty() || ctl.recordKeyProblem.isNotEmpty();
    sendNote.setVisible(!simple || warn);
    keyStatus.setVisible(!simple || keyNote);
    // 잡음 문턱 at its lowest (-80 dB) lets everything through: no line then; 따로도 저장 only while on
    const auto& s = ctl.settings();
    const bool gateOn = simple && s.gateThresholdDb > -79.5f, stemsOn = simple && s.recordStems;
    gateState.setText(K("잡음 문턱 · ") + juce::String(juce::roundToInt(s.gateThresholdDb)).replace("-", K("\xe2\x88\x92")) + " dB");
    stemsState.setText(K("따로도 저장 · 켜짐"));
    gateState.setVisible(gateOn);
    stemsState.setVisible(stemsOn);
    if (warn == warnRow && keyNote == keyNoteRow && gateOn == gateRow && stemsOn == stemsRow) return;
    warnRow = warn;
    keyNoteRow = keyNote;
    gateRow = gateOn;
    stemsRow = stemsOn;
    if (!simple) return;
    if (onSizeChanged) onSizeChanged();
    else setSize(preferredSize().x, preferredSize().y);
    resized();
}

SettingsView::~SettingsView() { ctl.removeChangeListener(this); }

static void selectText(juce::ComboBox& b, const juce::String& t, int fallbackId)
{
    for (int i = 0; i < b.getNumItems(); ++i)
        if (b.getItemText(i) == t) { b.setSelectedItemIndex(i, juce::dontSendNotification); return; }
    b.setSelectedId(fallbackId, juce::dontSendNotification);
}

void SettingsView::fillDevices()
{
    const juce::ScopedValueSetter<bool> svs(filling, true);
    auto& s = ctl.settings();
    auto* io = ctl.audio();

    micBox.clear(juce::dontSendNotification);
    capBox.clear(juce::dontSendNotification);
    for (auto& b : busBox) b.clear(juce::dontSendNotification);
    if (io == nullptr) return;

    const auto ins = io->inputNames(), outs = io->outputNames();
    int id = 1;
    for (auto& n : ins) micBox.addItem(n, id++);
    selectText(micBox, s.inputName, 0);

    outNames = outs;
    for (int b = 0; b < kRouteBuses; ++b) {
        auto& box = busBox[b];
        const auto items = deviceItems(s, b, outs);
        int selected = 1000;
        for (size_t i = 0; i < items.size(); ++i) {
            const int itemId = i == 0 ? 1000 : (int) i;   // item i >= 1 is outs[i - 1]
            box.addItem(items[i].label, itemId);
            box.setItemEnabled(itemId, items[i].enabled);
            if (i > 0 && items[i].name == route::busDevice(s, b)) selected = itemId;
        }
        box.setSelectedId(selected, juce::dontSendNotification);   // also a dimmed one (an old file may have it)
        box.setTooltip(route::busDevice(s, b));
    }

    capBox.addItem(K("없음"), 1000);
    id = 1;
    for (auto& n : ins) capBox.addItem(n, id++);
    selectText(capBox, s.captureName, 1000);

    sendNote.setText(sendWarning(s.outputName));
}

juce::String SettingsView::sendWarning(const juce::String& sendName)
{
    // measured 2026-12-03: Steam virtual devices drop audio about once a second
    if (sendName.containsIgnoreCase("Steam Streaming")) return K("끊김이 있어 권하지 않습니다");
    return {};
}

void SettingsView::applyDevices(int changedBus)
{
    auto& s = ctl.settings();
    s.inputName = micBox.getText();
    s.captureName = capBox.getSelectedId() == 1000 ? juce::String() : capBox.getText();
    if (SingEngine::validBus(changedBus)) {
        const int itemId = busBox[changedBus].getSelectedId();
        const auto name = (itemId == 1000 || !juce::isPositiveAndNotGreaterThan(itemId, outNames.size())) ? juce::String() : outNames[itemId - 1];
        // one device, one bus: a device a bus before this one has is refused (never taken from it)
        route::pickDevice(s, changedBus, name);
        fillDevices();
    }
    sendNote.setText(sendWarning(s.outputName));
    ctl.settingsChanged(true);
}

std::vector<SettingsView::DeviceItem> SettingsView::deviceItems(const AppSettings& s, int bus, const juce::StringArray& outs)
{
    std::vector<DeviceItem> items;
    items.push_back({ {}, route::isSend(bus) ? K("없음") : K("끔"), true });
    for (auto& n : outs) {
        const int owner = route::ownerAbove(s, bus, n);
        if (owner >= 0) items.push_back({ n, n + "  (" + route::usedByText(owner) + ")", false });
        else items.push_back({ n, n, true });
    }
    return items;
}

juce::String SettingsView::busHeadText(const AppSettings& s, int bus)
{
    auto t = route::busName(bus);
    if (route::busMute(s, bus)) return t + K(" · 음소거");
    const float g = route::busGain(s, bus);
    if (std::abs(g - 1.0f) > 1.0e-4f)
        t << K(" · ") << cellDbText(juce::Decibels::gainToDecibels((double) g, -60.0), -60.0);
    return t;
}

juce::String SettingsView::cellDbText(double db, double minDb)
{
    if (minDb <= -59.9 && db <= minDb + 0.05) return juce::String::fromUTF8("\xe2\x88\x92\xe2\x88\x9e dB");   // −∞
    const auto v = juce::String(std::abs(db) < 0.05 ? 0.0 : db, 1);
    return (db >= 0.05 ? "+" : "") + v.replace("-", juce::String::fromUTF8("\xe2\x88\x92")) + " dB";
}

void SettingsView::fillMatrix()
{
    const juce::ScopedValueSetter<bool> svs(filling, true);
    const auto& s = ctl.settings();
    for (int b = 0; b < kRouteBuses; ++b) {
        busHead[b].setText(simple ? juce::String(route::busId(b)) : busHeadText(s, b));
        if (busMuteChip[b].isOn() != route::busMute(s, b)) busMuteChip[b].setOn(route::busMute(s, b));
        const double db = juce::Decibels::gainToDecibels((double) route::busGain(s, b), -60.0);
        if (!busVol[b].isMouseButtonDown()) busVol[b].setValue(db, juce::dontSendNotification);
        busVol[b].setTooltip(route::busName(b) + K(" · ") + cellDbText(db, -60.0));
    }
    for (int b = 0; b < kRouteBuses; ++b)
        for (int r = 0; r < kRows; ++r) {
            const int src = r == 0 ? SrcVoice : (r == 1 ? SrcMr : SrcProg);
            const bool on = r == 1 ? route::mrRowOn(s, b) : route::cellOn(s, src, b);
            if (cellChip[r][b].isOn() != on) cellChip[r][b].setOn(on);
            auto& v = cellVal[r][b];
            if (!v.editing() && !v.isMouseButtonDown())
                v.setValue(juce::Decibels::gainToDecibels((double) route::cellGain(s, src, b), (double) route::cellMinDb(src, b)), juce::dontSendNotification);
            v.setAlpha(on ? 1.0f : 0.45f);   // an off cell keeps its level, shown dim
        }
}

void SettingsView::setDemo(bool on)
{
    demo = on;
    timerCallback();
}

void SettingsView::reload()
{
    fillDevices();
    const juce::ScopedValueSetter<bool> svs(filling, true);
    const auto& s = ctl.settings();
    gate.setValue(s.gateThresholdDb, juce::dontSendNotification);
    gateVal.setText(juce::String(juce::roundToInt(s.gateThresholdDb)) + " dB");
    singMod.setSelectedId(modsToId(s.singKey.mods), juce::dontSendNotification);
    talkMod.setSelectedId(modsToId(s.talkKey.mods), juce::dontSendNotification);
    singKey.setSelectedId(Hotkeys::vkToKeyChoice(s.singKey.vk) + 1, juce::dontSendNotification);
    talkKey.setSelectedId(Hotkeys::vkToKeyChoice(s.talkKey.vk) + 1, juce::dontSendNotification);
    recMod.setSelectedId(modsToId(s.recordKey.mods), juce::dontSendNotification);
    recKey.setSelectedId(Hotkeys::vkToKeyChoice(s.recordKey.vk) + 1, juce::dontSendNotification);
    folderBox.set(ctl.recordFolder().getFullPathName());
    stemsChip.setOn(s.recordStems);
    keyStatus.setText(ctl.hotkeyProblem.isNotEmpty() ? ctl.hotkeyProblem
                      : (ctl.recordKeyProblem.isNotEmpty() ? ctl.recordKeyProblem : K("게임 중에도 동작합니다")));
    fillMatrix();
}

// the main window's 목소리 / 반주 / 잡은 소리 sliders change the same B1 cells
void SettingsView::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (simple != simpleView(ctl)) applyViewMode();
    fillMatrix();
}

void SettingsView::timerCallback()
{
    const auto st = ctl.deviceStatus();
    bufVal.setText(st.mainOpen && st.sampleRate > 0
                       ? K("장치가 정한 값 (") + juce::String(1000.0 * st.bufferSize / st.sampleRate, 0) + " ms)"
                       : K("장치가 정한 값"));
    juce::String t;
    if (!ctl.audioEnabled()) t = K("소리 장치를 열지 않은 상태입니다");
    else if (!st.mainOpen) t = st.mainError.isNotEmpty() ? st.mainError : K("장치가 닫혀 있습니다");
    else {
        t << juce::String(st.sampleRate / 1000.0, 1) << " kHz" << K(" · 버퍼 ") << st.bufferSize;
        if (st.mainError.isNotEmpty()) t << K(" · ") << st.mainError;
        for (int b = 0; b < kRouteBuses; ++b)
            if (!route::isSend(b) && route::busDevice(ctl.settings(), b).isNotEmpty())
                t << K(" · ") << route::busId(b) << (st.busOpen[b] ? K(" 켜짐") : K(" 꺼짐"));
    }
    devStatus.setText(t);

    // one warning line: the send device's own caution first, then the first bus with a problem
    juce::String warn = sendWarning(ctl.settings().outputName);
    const auto buses = ctl.busStatus();
    for (int b = 0; b < kRouteBuses && warn.isEmpty(); ++b)
        if (buses[(size_t) b].problem) warn = juce::String(route::busId(b)) + ": " + buses[(size_t) b].note;
    const bool isHint = warn.isEmpty();
    for (int b = 0; b < kRouteBuses && warn.isEmpty(); ++b)   // then a gentle hint
        if (buses[(size_t) b].hint.isNotEmpty()) warn = buses[(size_t) b].hint;
    sendNote.setText(warn);
    sendNote.setColour(isHint ? theme::sub : juce::Colour(0xffe0b050));
    noteIsWarning = !isHint && warn.isNotEmpty();
    updateSimpleRows();

    auto& eng = ctl.engine();
    for (int b = 0; b < kRouteBuses; ++b) {
        const bool hasDev = route::busDevice(ctl.settings(), b).isNotEmpty() && !route::busMute(ctl.settings(), b);
        const float pk = demo ? (!hasDev ? 0.0f : (b == BusB1 ? 0.5f : (b == BusA1 ? 0.18f : 0.12f))) : eng.busPeak(b, true);
        busMeter[b].set(pk, pk >= 0.999f);
    }
}

void SettingsView::paint(juce::Graphics& g) { g.fillAll(panel); }

void SettingsView::resized()
{
    if (simple) { layoutSimple(); return; }
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);

    devPlate.setBounds(r.removeFromTop(kDevPlateH));
    r.removeFromTop(12);
    {
        auto c = devPlate.content();
        c.translate(devPlate.getX(), devPlate.getY());
        constexpr int labelW = 96, gap = 10, muteW = 64;
        auto row = c.removeFromTop(34);
        micL.setBounds(row.removeFromLeft(labelW));
        micBox.setBounds(row);
        c.removeFromTop(10);
        // one row per bus: label, the device over the full width, mute; the meter right below the device
        auto busRow = [&](int b) {
            auto rr = c.removeFromTop(30);
            busRowL[b].setBounds(rr.removeFromLeft(labelW));
            busMuteChip[b].setBounds(rr.removeFromRight(muteW).withSizeKeepingCentre(muteW, 26));
            rr.removeFromRight(8);
            busBox[b].setBounds(rr);
            c.removeFromTop(3);
            busMeter[b].setBounds(c.removeFromTop(6).withX(rr.getX()).withWidth(rr.getWidth()));
        };
        listenHead.setBounds(c.removeFromTop(20));
        c.removeFromTop(4);
        busRow(BusA1);
        c.removeFromTop(8);
        busRow(BusA2);
        c.removeFromTop(10);
        sendHead.setBounds(c.removeFromTop(20));
        c.removeFromTop(4);
        busRow(BusB1);
        c.removeFromTop(14);
        // the source x bus grid: three equal columns A1 · A2 · B1
        const int colW = (c.getWidth() - labelW - 2 * gap) / 3;
        auto col = [&](juce::Rectangle<int> rr, int b) { return rr.withTrimmedLeft(labelW + b * (colW + gap)).withWidth(colW); };
        auto heads = c.removeFromTop(20);
        for (int b = 0; b < kRouteBuses; ++b) busHead[b].setBounds(col(heads, b));
        c.removeFromTop(4);
        for (int r2 = 0; r2 < kRows; ++r2) {
            auto rr = c.removeFromTop(30);
            if (r2 < kRows - 1) c.removeFromTop(8);
            rowL[r2].setBounds(rr.withWidth(labelW));
            for (int b = 0; b < kRouteBuses; ++b) {
                auto cell = col(rr, b);
                cellChip[r2][b].setBounds(cell.removeFromLeft(48).withSizeKeepingCentre(48, 26));
                cell.removeFromLeft(8);
                cellVal[r2][b].setBounds(cell.withSizeKeepingCentre(cell.getWidth(), 26));
            }
        }
        c.removeFromTop(8);
        sendNote.setBounds(c.removeFromTop(18));
        c.removeFromTop(4);
        auto st = c.removeFromTop(26);
        detailBtn.setBounds(st.removeFromRight(72));
        st.removeFromRight(8);
        devStatus.setBounds(st);
        c.removeFromTop(8);
        auto cap = c.removeFromTop(34);
        capL.setBounds(cap.removeFromLeft(labelW));
        capBox.setBounds(cap);
        c.removeFromTop(8);
        auto buf = c.removeFromTop(34);
        bufL.setBounds(buf.removeFromLeft(labelW));
        bufVal.setBounds(buf.withTrimmedLeft(4));
    }

    soundPlate.setBounds(r.removeFromTop(kSoundPlateH));
    r.removeFromTop(12);
    {
        auto c = soundPlate.content();
        c.translate(soundPlate.getX(), soundPlate.getY());
        auto row = c.removeFromTop(30);
        gateL.setBounds(row.removeFromLeft(96));
        gateVal.setBounds(row.removeFromRight(64));
        gate.setBounds(row.reduced(12, 0));
    }

    keyPlate.setBounds(r.removeFromTop(kKeyPlateH));
    r.removeFromTop(12);
    recPlate.setBounds(r.removeFromTop(kRecPlateH));
    {
        auto c = recPlate.content();
        c.translate(recPlate.getX(), recPlate.getY());
        auto a = c.removeFromTop(34);
        c.removeFromTop(8);
        folderL.setBounds(a.removeFromLeft(96));
        folderOpen.setBounds(a.removeFromRight(56).withSizeKeepingCentre(56, 30));
        a.removeFromRight(8);
        folderChange.setBounds(a.removeFromRight(72).withSizeKeepingCentre(72, 30));
        a.removeFromRight(8);
        folderBox.setBounds(a);
        auto b = c.removeFromTop(30);
        stemsL.setBounds(b.removeFromLeft(96));
        stemsChip.setBounds(b.removeFromLeft(56).withSizeKeepingCentre(56, 26));
        b.removeFromLeft(16);
        stemsNote.setBounds(b);
    }
    {
        auto c = keyPlate.content();
        c.translate(keyPlate.getX(), keyPlate.getY());
        auto row = [&c](juce::Component& l, juce::ComboBox& m, juce::ComboBox& k) {
            auto rr = c.removeFromTop(34);
            c.removeFromTop(8);
            l.setBounds(rr.removeFromLeft(96));
            const int w = (rr.getWidth() - 10) / 2;
            m.setBounds(rr.removeFromLeft(w));
            rr.removeFromLeft(10);
            k.setBounds(rr);
        };
        row(singL, singMod, singKey);
        row(talkL, talkMod, talkKey);
        row(recKeyL, recMod, recKey);
        keyStatus.setBounds(c.removeFromTop(20));
    }
}

// 심플: 소리 길 (mic, a row per bus, the on / off grid, one volume per bus, a warning only when there is one),
// 단축키 (the note only for a problem), 녹음 (the folder)
void SettingsView::layoutSimple()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);
    constexpr int labelW = 96, gap = 10, muteW = 64;

    devPlate.setBounds(r.removeFromTop(simpleDevH()));
    r.removeFromTop(12);
    {
        auto c = devPlate.content();
        c.translate(devPlate.getX(), devPlate.getY());
        auto row = c.removeFromTop(34);
        micL.setBounds(row.removeFromLeft(labelW));
        micBox.setBounds(row);
        c.removeFromTop(10);
        for (int b : { (int) BusA1, (int) BusA2, (int) BusB1 }) {
            auto rr = c.removeFromTop(30);
            if (b != BusB1) c.removeFromTop(8);
            busRowL[b].setBounds(rr.removeFromLeft(labelW));
            busMuteChip[b].setBounds(rr.removeFromRight(muteW).withSizeKeepingCentre(muteW, 26));
            rr.removeFromRight(8);
            busBox[b].setBounds(rr);
        }
        c.removeFromTop(14);
        // the grid: three equal columns, the head, the switch and the volume centred in each
        const int colW = (c.getWidth() - labelW - 2 * gap) / 3;
        auto col = [&](juce::Rectangle<int> rr, int b) { return rr.withTrimmedLeft(labelW + b * (colW + gap)).withWidth(colW); };
        auto heads = c.removeFromTop(20);
        for (int b = 0; b < kRouteBuses; ++b) busHead[b].setBounds(col(heads, b));
        c.removeFromTop(4);
        for (int r2 = 0; r2 < kRows; ++r2) {
            auto rr = c.removeFromTop(30);
            c.removeFromTop(8);
            rowL[r2].setBounds(rr.withWidth(labelW));
            for (int b = 0; b < kRouteBuses; ++b) cellChip[r2][b].setBounds(col(rr, b).withSizeKeepingCentre(56, 26));
        }
        auto vr = c.removeFromTop(30);
        volL.setBounds(vr.withWidth(labelW));
        for (int b = 0; b < kRouteBuses; ++b) busVol[b].setBounds(col(vr, b));
        if (gateRow) {
            c.removeFromTop(8);
            gateState.setBounds(c.removeFromTop(18));
        }
        if (warnRow) {
            c.removeFromTop(8);
            sendNote.setBounds(c.removeFromTop(18));
        }
    }

    keyPlate.setBounds(r.removeFromTop(simpleKeyH()));
    r.removeFromTop(12);
    {
        auto c = keyPlate.content();
        c.translate(keyPlate.getX(), keyPlate.getY());
        int n = 0;
        auto row = [&](juce::Component& l, juce::ComboBox& m, juce::ComboBox& k) {
            if (n++ > 0) c.removeFromTop(8);
            auto rr = c.removeFromTop(34);
            l.setBounds(rr.removeFromLeft(labelW));
            const int w = (rr.getWidth() - 10) / 2;
            m.setBounds(rr.removeFromLeft(w));
            rr.removeFromLeft(10);
            k.setBounds(rr);
        };
        row(singL, singMod, singKey);
        row(talkL, talkMod, talkKey);
        row(recKeyL, recMod, recKey);
        if (keyNoteRow) {
            c.removeFromTop(8);
            keyStatus.setBounds(c.removeFromTop(20));
        }
    }

    recPlate.setBounds(r.removeFromTop(simpleRecH()));
    {
        auto c = recPlate.content();
        c.translate(recPlate.getX(), recPlate.getY());
        auto a = c.removeFromTop(34);
        folderL.setBounds(a.removeFromLeft(labelW));
        folderOpen.setBounds(a.removeFromRight(56).withSizeKeepingCentre(56, 30));
        a.removeFromRight(8);
        folderChange.setBounds(a.removeFromRight(72).withSizeKeepingCentre(72, 30));
        a.removeFromRight(8);
        folderBox.setBounds(a);
        if (stemsRow) {
            c.removeFromTop(8);
            stemsState.setBounds(c.removeFromTop(18));
        }
    }
}

}  // namespace sm::ui
