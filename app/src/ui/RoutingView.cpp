// RoutingView.cpp - 소리 길 자세히 (see Views.h)
#include "ui/Views.h"

namespace sm::ui {

using namespace sm::theme;

static juce::String dbPeakText(float linear)
{
    if (linear < 1.0e-5f) return juce::String::fromUTF8("\xe2\x88\x92\xe2\x88\x9e");   // −∞
    const double db = 20.0 * std::log10((double) linear);
    return juce::String(db, 1).replace("-", juce::String::fromUTF8("\xe2\x88\x92")) + " dB";
}

RoutingView::RoutingView(Controller& c) : ctl(c)
{
    addAndMakeVisible(header);
    for (auto* p : { &busPlate, &cellPlate }) addAndMakeVisible(p);
    for (juce::Component* comp : std::initializer_list<juce::Component*> { &masterL, &muteL, &preL, &postL, &peakL, &singOnlyL, &singOnly, &note })
        addAndMakeVisible(comp);
    for (auto& l : srcL) addAndMakeVisible(l);

    for (int b = 0; b < kRouteBuses; ++b) {
        for (juce::Component* comp : std::initializer_list<juce::Component*> { &busHead[b], &busDev[b], &busInfo[b], &busInfo2[b], &peak[b],
                                                                                &master[b], &mute[b], &pre[b], &post[b], &cellHead[b] })
            addAndMakeVisible(comp);
        for (Text* t : { &busDev[b], &busInfo[b], &busInfo2[b], &peak[b] }) {
            t->setJustification(juce::Justification::centredLeft);
            t->setFontPx(13.0f);
            t->setColour(sub);
        }
        busDev[b].setEllipsis(true);
        busInfo[b].setEllipsis(true);
        busInfo2[b].setEllipsis(true);

        auto& m = master[b];
        m.setRange(-60.0, 6.0, 0.1);
        m.textFromValueFunction = [](double v) { return SettingsView::cellDbText(v, -60.0); };
        m.valueFromTextFunction = [](const juce::String& t) {
            const auto s = t.replace(juce::String::fromUTF8("\xe2\x88\x92"), "-").retainCharacters("-+.0123456789");
            return s.isEmpty() ? -60.0 : s.getDoubleValue();
        };
        m.setDoubleClickReturnValue(true, 0.0);
        m.onValueChange = [this, b] {
            if (filling) return;
            const double db = master[b].getValue();
            route::setBusGain(ctl.settings(), b, db <= -59.95 ? 0.0f : (float) juce::Decibels::decibelsToGain(db));
            ctl.settingsChanged();
        };
        mute[b].setLabels(K("음소거"), K("음소거"));
        mute[b].setOnColour(juce::Colour(0xffd0453b));
        mute[b].onChange = [this, b](bool on) {
            if (filling) return;
            route::setBusMute(ctl.settings(), b, on);
            ctl.settingsChanged();
        };

        for (int src = 0; src < kRouteSrcs; ++src) {
            auto& ch = chip[src][b];
            auto& v = val[src][b];
            addAndMakeVisible(ch);
            addAndMakeVisible(v);
            ch.onChange = [this, src, b](bool on) {
                if (filling) return;
                route::setCellOn(ctl.settings(), src, b, on);
                ctl.settingsChanged();
            };
            const double lo = route::cellMinDb(src, b), hi = route::cellMaxDb(src, b);
            v.setRange(lo, hi, 0.1);
            v.textFromValueFunction = [lo](double x) { return SettingsView::cellDbText(x, lo); };
            v.valueFromTextFunction = [lo](const juce::String& t) {
                const auto s = t.replace(juce::String::fromUTF8("\xe2\x88\x92"), "-").retainCharacters("-+.0123456789");
                return s.isEmpty() ? lo : s.getDoubleValue();
            };
            {
                AppSettings d;
                route::migrateFromLegacy(d);
                v.setDoubleClickReturnValue(true, juce::Decibels::gainToDecibels((double) route::cellGain(d, src, b), lo));
            }
            v.onValueChange = [this, src, b, lo] {
                if (filling) return;
                const double db = val[src][b].getValue();
                const float g = (lo <= -59.9 && db <= lo + 0.05) ? 0.0f : (float) juce::Decibels::decibelsToGain(db);
                route::setCellGain(ctl.settings(), src, b, g);
                ctl.settingsChanged();
            };
        }
    }
    singOnly.onChange = [this](bool on) {
        if (filling) return;
        ctl.settings().loopInTalk = !on;
        ctl.settingsChanged();
    };

    reload();
    ctl.addChangeListener(this);
    timerCallback();
    startTimerHz(15);
}

RoutingView::~RoutingView() { ctl.removeChangeListener(this); }

void RoutingView::reload()
{
    const juce::ScopedValueSetter<bool> svs(filling, true);
    const auto& s = ctl.settings();
    for (int b = 0; b < kRouteBuses; ++b) {
        const auto dev = route::busDevice(s, b);
        busDev[b].setText(dev.isNotEmpty() ? dev : (route::isSend(b) ? K("장치 없음") : K("꺼짐")));
        if (!master[b].editing() && !master[b].isMouseButtonDown())
            master[b].setValue(juce::Decibels::gainToDecibels((double) route::busGain(s, b), -60.0), juce::dontSendNotification);
        if (mute[b].isOn() != route::busMute(s, b)) mute[b].setOn(route::busMute(s, b));
        for (int src = 0; src < kRouteSrcs; ++src) {
            const bool on = route::cellOn(s, src, b);
            if (chip[src][b].isOn() != on) chip[src][b].setOn(on);
            auto& v = val[src][b];
            if (!v.editing() && !v.isMouseButtonDown())
                v.setValue(juce::Decibels::gainToDecibels((double) route::cellGain(s, src, b), (double) route::cellMinDb(src, b)), juce::dontSendNotification);
            v.setAlpha(on ? 1.0f : 0.45f);
        }
    }
    singOnly.setOn(!s.loopInTalk);
}

void RoutingView::setDemo(bool on)
{
    demo = on;
    timerCallback();
}

void RoutingView::timerCallback()
{
    auto& eng = ctl.engine();
    const auto buses = ctl.busStatus();
    const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    juce::String firstNote, hint;
    for (int b = 0; b < kRouteBuses; ++b) {
        const auto& st = buses[(size_t) b];
        float pk0 = eng.busPeak(b, false), pk1 = eng.busPeak(b, true);
        int clips = eng.busClipCount(b);
        const bool demoDev = route::busDevice(ctl.settings(), b).isNotEmpty();
        if (demo) {   // made-up levels only where a device is picked; a muted bus shows the level before its fader
            static const float d0[kRouteBuses] = { 0.30f, 0.22f, 0.62f };
            pk0 = demoDev ? d0[b] : 0.0f;
            pk1 = demoDev && !route::busMute(ctl.settings(), b) ? pk0 * route::busGain(ctl.settings(), b) : 0.0f;
            clips = 0;
        }
        pre[b].set(pk0, false);
        // peak hold 1.5 s; the clip lamp stays 3 s after a block reached 0 dBFS
        if (pk1 >= hold[b] || now > holdUntil[b]) { hold[b] = pk1; holdUntil[b] = now + 1.5; }
        if (clips != clipSeen[b]) { clipSeen[b] = clips; clipUntil[b] = now + 3.0; }
        const bool clipped = now < clipUntil[b];
        post[b].set(pk1, clipped);
        peak[b].setText(dbPeakText(hold[b]) + (clipped ? K(" · 넘침") : juce::String()));
        peak[b].setColour(clipped ? juce::Colour(0xffe05a4f) : text);

        juce::String i1, i2;
        auto rateText = [](double rate) { return juce::String(rate / 1000.0, std::abs(rate - 1000.0 * std::round(rate / 1000.0)) < 1.0 ? 0 : 1); };
        if (demo && demoDev) {
            static const char* demo1[kRouteBuses] = { "48 kHz · 버퍼 480 · 끊김 0", "44.1 kHz · 버퍼 441 · 끊김 0", "48 kHz · 버퍼 480" };
            static const char* demo2[kRouteBuses] = { "지연 35 ms · 보정 +41 ppm", "지연 36 ms · 보정 -12 ppm", "클럭 기준 (마이크 장치)" };
            i1 = K(demo1[b]);
            i2 = K(demo2[b]);
        } else if (demo) {
            i1 = K("꺼짐");
        } else if (st.open) {
            i1 << rateText(st.rate) << " kHz" << K(" · 버퍼 ") << st.buffer;
            if (route::isSend(b)) {
                i2 = K("클럭 기준 (마이크 장치)");
            } else {
                i1 << K(" · 끊김 ") << st.dropouts;
                i2 << K("지연 ") << juce::String(juce::roundToInt(st.bridgeMs)) << " ms" << K(" · 보정 ") << (st.ppm >= 0 ? "+" : "")
                   << juce::String(juce::roundToInt(st.ppm)) << " ppm";
            }
        } else {
            i1 = st.device.isEmpty() ? K("꺼짐") : (st.note.isNotEmpty() ? st.note : K("닫혀 있음"));
        }
        busInfo[b].setText(i1);
        busInfo2[b].setText(i2);
        busInfo[b].setColour(st.problem && !demo ? juce::Colour(0xffe0b050) : sub);
        if (firstNote.isEmpty() && st.problem && !demo) firstNote = juce::String(route::busId(b)) + ": " + st.note;
        if (hint.isEmpty()) hint = st.hint;
    }
    note.setText(firstNote.isNotEmpty() ? firstNote
                 : (hint.isNotEmpty() ? hint : K("B1 이 녹음됩니다. A 버스는 장치마다 클럭을 맞춰 보냅니다.")));
    note.setColour(firstNote.isNotEmpty() ? juce::Colour(0xffe0b050) : sub);
}

void RoutingView::paint(juce::Graphics& g) { g.fillAll(panel); }

juce::Rectangle<int> RoutingView::col(juce::Rectangle<int> row, int b) const
{
    return row.withTrimmedLeft(kLabelW + b * (kColW + kGap)).withWidth(kColW);
}

void RoutingView::resized()
{
    auto r = getLocalBounds();
    header.setBounds(r.removeFromTop(HeaderBar::height));
    r.reduce(16, 16);

    busPlate.setBounds(r.removeFromTop(kBusPlateH));
    r.removeFromTop(12);
    {
        auto c = busPlate.content();
        c.translate(busPlate.getX(), busPlate.getY());
        auto take = [&c](int h, int gapAfter) { auto row = c.removeFromTop(h); c.removeFromTop(gapAfter); return row; };
        auto heads = take(20, 0), devs = take(18, 0), info = take(18, 0), info2 = take(18, 8);
        auto ms = take(30, 8), mu = take(30, 8), pr = take(12, 6), po = take(12, 6), pk = take(18, 0);
        masterL.setBounds(ms.withWidth(kLabelW));
        muteL.setBounds(mu.withWidth(kLabelW));
        preL.setBounds(pr.withWidth(kLabelW).expanded(0, 3));
        postL.setBounds(po.withWidth(kLabelW).expanded(0, 3));
        peakL.setBounds(pk.withWidth(kLabelW));
        for (int b = 0; b < kRouteBuses; ++b) {
            busHead[b].setBounds(col(heads, b));
            busDev[b].setBounds(col(devs, b));
            busInfo[b].setBounds(col(info, b));
            busInfo2[b].setBounds(col(info2, b));
            master[b].setBounds(col(ms, b).withSizeKeepingCentre(kColW, 26));
            mute[b].setBounds(col(mu, b).removeFromLeft(64).withSizeKeepingCentre(64, 26));
            pre[b].setBounds(col(pr, b));
            post[b].setBounds(col(po, b));
            peak[b].setBounds(col(pk, b));
        }
    }

    cellPlate.setBounds(r.removeFromTop(kCellPlateH));
    {
        auto c = cellPlate.content();
        c.translate(cellPlate.getX(), cellPlate.getY());
        auto heads = c.removeFromTop(20);
        c.removeFromTop(6);
        for (int b = 0; b < kRouteBuses; ++b) cellHead[b].setBounds(col(heads, b));
        for (int src = 0; src < kRouteSrcs; ++src) {
            auto row = c.removeFromTop(30);
            if (src < kRouteSrcs - 1) c.removeFromTop(8);
            srcL[src].setBounds(row.withWidth(kLabelW));
            for (int b = 0; b < kRouteBuses; ++b) {
                auto cell = col(row, b);
                chip[src][b].setBounds(cell.removeFromLeft(48).withSizeKeepingCentre(48, 26));
                cell.removeFromLeft(8);
                val[src][b].setBounds(cell.withSizeKeepingCentre(cell.getWidth(), 26));
            }
        }
        c.removeFromTop(10);
        auto so = c.removeFromTop(30);
        singOnlyL.setBounds(so.removeFromLeft(kLabelW + kColW));
        singOnly.setBounds(so.removeFromLeft(48).withSizeKeepingCentre(48, 26));
        c.removeFromTop(8);
        note.setBounds(c.removeFromTop(18));
    }
}

}  // namespace sm::ui
