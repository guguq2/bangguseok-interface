#include "ui/Views.h"

namespace sm::ui {

using namespace sm::theme;

static const char* kStepTitle[4] = { "마이크 고르기", "가상 케이블 확인", "디스코드·게임 설정", "지연 측정" };
static const char* kStepNote[4] = { "노래할 마이크를 고릅니다", "VB-Cable이 보이는지 확인합니다",
                                    "입력 장치를 CABLE Output으로 바꾸는 법", "버튼 한 번, ms로 표시" };
static const char* kStepAction[4] = { "다음", "확인", "다음", "측정" };

void SetupView::StepRow::paint(juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat();
    fillBox(g, r, 8.0f, current ? accentSoft : panel, current ? accent : line);
    auto a = r.reduced(12.0f, 0.0f);
    const auto numR = a.removeFromLeft(28.0f).withSizeKeepingCentre(28.0f, 28.0f);
    g.setColour(current ? accent : panel2);
    g.fillEllipse(numR);
    if (!current) {
        g.setColour(line);
        g.drawEllipse(numR.reduced(0.5f), 1.0f);
    }
    drawText(g, juce::String(number), numR, font(13.0f, true), current ? accentInk : text);
    a.removeFromLeft(12.0f);
    a.removeFromRight(100.0f);  // room for the badge / button
    auto t = a.withSizeKeepingCentre(a.getWidth(), 42.0f);
    drawText(g, title, t.removeFromTop(21.0f), font(14.0f, true), text, juce::Justification::centredLeft);
    drawText(g, note, t, font(13.0f), sub, juce::Justification::centredLeft);
}

SetupView::SetupView(Controller& c) : ctl(c)
{
    addAndMakeVisible(header);
    for (int i = 0; i < 4; ++i) {
        rows[i].number = i + 1;
        rows[i].title = K(kStepTitle[i]);
        rows[i].note = K(kStepNote[i]);
        addAndMakeVisible(rows[i]);
        rows[i].addChildComponent(rowBadges[i]);
    }
    makePrimary(rowBtn);
    rowBtn.onClick = [this] { action(); };
    addAndMakeVisible(detail);
    addChildComponent(micBox);
    addChildComponent(micBar);
    addAndMakeVisible(detailTitle);
    addAndMakeVisible(detailNote);
    guide.getProperties().set("multiline", true);
    guide.setFont(font(14.0f));
    guide.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(guide);
    cableLink.setFont(font(14.0f), false, juce::Justification::centred);
    cableLink.setColour(juce::HyperlinkButton::textColourId, accent);
    cableLink.setTooltip("https://vb-audio.com/Cable/");
    addChildComponent(cableLink);
    makePrimary(measureBtn);
    addChildComponent(measureBtn);
    measureBtn.onClick = [this] { action(); };
    for (auto* b : { &prevBtn, &nextBtn }) addAndMakeVisible(b);
    prevBtn.onClick = [this] { if (step > 0) setStep(step - 1); };
    nextBtn.onClick = [this] {
        if (step < 3) setStep(step + 1);
        else {
            ctl.settings().firstRunDone = true;
            ctl.settingsChanged();
            if (onFinish) onFinish();
        }
    };
    micBox.onChange = [this] {
        if (micBox.getText().isNotEmpty() && micBox.getText() != ctl.settings().inputName) {
            ctl.settings().inputName = micBox.getText();
            ctl.settingsChanged(true);
        }
    };

    ctl.addChangeListener(this);
    setStep(0);
    startTimerHz(20);
}

SetupView::~SetupView() { ctl.removeChangeListener(this); }

void SetupView::setStep(int s)
{
    step = juce::jlimit(0, 3, s);
    if (step > 0) for (int i = 0; i < step; ++i) done[i] = done[i] || i < step;
    refresh();
    resized();
}

void SetupView::action()
{
    auto& st = ctl.settings();
    switch (step) {
        case 0:
            if (micBox.getText().isNotEmpty()) st.inputName = micBox.getText();
            ctl.settingsChanged(true);
            done[0] = true;
            setStep(1);
            break;
        case 1:
            if (ctl.audio() != nullptr) ctl.audio()->rescan();
            if (hasCable()) {
                if (!AudioIO::isCableInput(st.outputName)) st.outputName = ctl.audio()->findCableInput();
                if (!AudioIO::isCableOutput(st.captureName)) st.captureName = ctl.audio()->findCableOutput();
                ctl.settingsChanged(true);
                done[1] = true;
                setStep(2);
            } else {
                refresh();
            }
            break;
        case 2:
            done[2] = true;
            setStep(3);
            break;
        default: {
            const auto err = ctl.startLatencyMeasure();
            if (err.isNotEmpty()) {
                detailNote.setText(err);
                if (!hasCable()) done[3] = true;  // nothing to measure: estimate only
            }
            refresh();
            break;
        }
    }
}

void SetupView::changeListenerCallback(juce::ChangeBroadcaster*) { refresh(); }

void SetupView::timerCallback()
{
    if (step == 0) {
        const float pk = ctl.engine().micPeak();
        const float db = pk > 1.0e-6f ? 20.0f * std::log10(pk) : -100.0f;
        micBar.setValue(juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f));
    }
    if (step == 3) {
        const auto li = ctl.latency();
        if (!li.running && li.measured && !done[3]) { done[3] = true; refresh(); }
    }
}

void SetupView::refresh()
{
    header.setStatus(juce::String(step + 1) + " / 4");
    for (int i = 0; i < 4; ++i) {
        rows[i].current = i == step;
        rows[i].done = done[i];
        rows[i].repaint();
        const bool showBadge = i != step;
        rowBadges[i].setVisible(showBadge);
        rowBadges[i].set(done[i] ? K("완료") : K("대기"), done[i]);
    }
    rowBtn.setButtonText(K(kStepAction[step]));
    rowBtn.setVisible(true);
    if (rowBtn.getParentComponent() != &rows[step]) rows[step].addAndMakeVisible(rowBtn);

    micBox.setVisible(step == 0);
    micBar.setVisible(step == 0);
    guide.setVisible(step == 2);
    const bool noCable = step == 1 && !hasCable();
    if (cableLink.isVisible() != noCable) {
        cableLink.setVisible(noCable);
        resized();
    }
    measureBtn.setVisible(false);

    auto& st = ctl.settings();
    switch (step) {
        case 0: {
            detailTitle.setText(K("어느 마이크로 부르나요?"));
            detailNote.setText(K("소리를 내면 막대가 움직입니다"));
            micBox.clear(juce::dontSendNotification);
            int id = 1, sel = 0;
            for (auto& n : ctl.inputNames()) {
                if (AudioIO::isCableOutput(n)) continue;
                micBox.addItem(n, id);
                if (n == st.inputName) sel = id;
                ++id;
            }
            if (sel > 0) micBox.setSelectedId(sel, juce::dontSendNotification);
            else if (micBox.getNumItems() > 0) micBox.setSelectedItemIndex(0, juce::dontSendNotification);
            break;
        }
        case 1:
            if (hasCable()) {
                detailTitle.setText(K("가상 케이블을 찾았습니다"));
                detailNote.setText(K("보내는 곳: ") + ctl.audio()->findCableInput());
            } else {
                detailTitle.setText(K("가상 케이블이 없습니다"));
                detailNote.setText(K("무료 VB-Cable을 설치하고 PC를 다시 켠 뒤 확인을 누르세요"));
            }
            break;
        case 2:
            detailTitle.setText(K("입력 장치를 CABLE Output으로"));
            detailNote.setText(K("듣는 장치(헤드폰)는 그대로 둡니다"));
            guide.setText(K("디스코드: 설정 > 음성 및 비디오 > 입력 장치\n"
                            "게임 보이스챗: 마이크 장치\n"
                            "OBS: 오디오 입력 캡처 > 장치"),
                          juce::dontSendNotification);
            break;
        default: {
            const auto li = ctl.latency();
            const bool hasNumber = ctl.deviceStatus().mainOpen;
            if (li.running) {
                detailTitle.setText(K("측정 중..."));
                detailNote.setText(K("짧은 딸깍 소리가 보내는 곳으로 나갑니다"));
            } else if (li.measured) {
                detailTitle.setText(K("마이크→상대 ") + juce::String(juce::roundToInt(li.totalMs)) + " ms");
                detailNote.setText(K("통과 ") + juce::String(li.loopMs, 1) + K(" · 입력 ") + juce::String(li.inputMs, 1)
                                   + K(" · 처리 ") + juce::String(li.processMs, 1) + " ms");
            } else if (hasNumber) {
                detailTitle.setText(K("약 ") + juce::String(juce::roundToInt(li.totalMs)) + K(" ms (추정)"));
                detailNote.setText(li.message.isNotEmpty() ? li.message
                                   : (hasCable() ? K("측정을 누르세요") : K("가상 케이블이 없어 장치 보고값으로 추정합니다")));
            } else {
                detailTitle.setText(K("측정 전"));
                detailNote.setText(hasCable() ? K("측정을 누르세요") : K("가상 케이블이 없어 측정할 수 없습니다"));
            }
            break;
        }
    }
    nextBtn.setButtonText(step < 3 ? K("건너뛰기") : K("마침"));
    makePrimary(nextBtn, step == 3);
    prevBtn.setEnabled(step > 0);
}

void SetupView::paint(juce::Graphics& g) { g.fillAll(panel); }

void SetupView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);
    for (int i = 0; i < 4; ++i) {
        rows[i].setBounds(r.removeFromTop(60));
        r.removeFromTop(i < 3 ? 8 : 12);
        auto right = rows[i].getLocalBounds().reduced(12, 0).removeFromRight(88);
        rowBadges[i].setBounds(right.withSizeKeepingCentre(56, 22).withX(right.getRight() - 56));
    }
    {
        auto right = rows[step].getLocalBounds().reduced(12, 0).removeFromRight(88);
        rowBtn.setBounds(right.withSizeKeepingCentre(72, 36).withX(right.getRight() - 72));
    }

    detail.setBounds(r.removeFromTop(16 + 24 + 20 + 12 + 92 + 16));
    r.removeFromTop(12);
    auto c = detail.getBounds().reduced(Plate::pad);
    {   // centre the step's content block vertically inside the plate
        const int extra = step == 0 ? 12 + 34 + 16 + 10 : (step == 2 ? 12 + 92 : (cableLink.isVisible() ? 12 + 28 : 0));
        c = c.withSizeKeepingCentre(c.getWidth(), juce::jmin(c.getHeight(), 24 + 20 + extra));
    }
    detailTitle.setBounds(c.removeFromTop(24));
    detailNote.setBounds(c.removeFromTop(20));
    c.removeFromTop(12);
    auto box = c.withSizeKeepingCentre(420, c.getHeight());
    micBox.setBounds(box.removeFromTop(34));
    micBar.setBounds(box.withTrimmedTop(16).removeFromTop(10));
    guide.setBounds(c.withSizeKeepingCentre(360, c.getHeight()));
    measureBtn.setBounds(c.withSizeKeepingCentre(120, 36));
    cableLink.setBounds(c.removeFromTop(28).withSizeKeepingCentre(360, 28));

    auto nav = r.removeFromTop(36).withSizeKeepingCentre(2 * 104 + 12, 36);
    prevBtn.setBounds(nav.removeFromLeft(104));
    nav.removeFromLeft(12);
    nextBtn.setBounds(nav);
}

}  // namespace sm::ui
