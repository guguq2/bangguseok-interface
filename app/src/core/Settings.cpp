#include "core/Settings.h"
#include "core/VoicePresets.h"

namespace sm {

static juce::String vkName(int vk)
{
    if (vk >= 0x70 && vk <= 0x87) return "F" + juce::String(vk - 0x70 + 1);
    if (vk >= 0x60 && vk <= 0x69) return "Num " + juce::String(vk - 0x60);
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return juce::String::charToString((juce::juce_wchar) vk);
    switch (vk) {
        case 0x13: return "Pause";
        case 0x91: return "ScrollLock";
        case 0x2D: return "Insert";
        case 0x24: return "Home";
        case 0x23: return "End";
        case 0x21: return "PageUp";
        case 0x22: return "PageDown";
        default: break;
    }
    return vk == 0 ? juce::String("-") : "0x" + juce::String::toHexString(vk);
}

juce::String hotkeyToText(const Hotkey& h)
{
    juce::String s;
    if (h.mods & 2) s << "Ctrl+";
    if (h.mods & 1) s << "Alt+";
    if (h.mods & 4) s << "Shift+";
    return s + vkName(h.vk);
}

AppSettings::AppSettings()
{
    tune.key = 0;
    tune.scale = singdsp::Scale::Major;
    singdsp::applyScale(tune);
    // harmony: voice 1 a third above on the left (on), voice 2 a fifth above on the right (off)
    harmonyVoices[0] = { true, 2, -9.0f, -0.5f };
    harmonyVoices[1] = { false, 4, -9.0f, 0.5f };
}

static const int kHarmonyDegrees[4] = { 2, 4, -2, 7 };

static int validDegrees(int d)
{
    for (int x : kHarmonyDegrees) if (x == d) return d;
    return 2;
}

static juce::var hotkeyVar(const Hotkey& h)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("vk", h.vk);
    o->setProperty("mods", h.mods);
    return juce::var(o);
}

static Hotkey hotkeyFrom(const juce::var& v, Hotkey def)
{
    if (!v.isObject()) return def;
    Hotkey h;
    h.vk = (int) v.getProperty("vk", def.vk);
    h.mods = (int) v.getProperty("mods", def.mods);
    return h;
}

juce::var AppSettings::toVar() const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("version", 2);   // 2: "routing" (0.4.x ignores it and reads its old keys)

    auto* dev = new juce::DynamicObject();
    dev->setProperty("type", deviceType);
    dev->setProperty("input", inputName);
    dev->setProperty("output", outputName);
    dev->setProperty("monitor", monitorName);
    dev->setProperty("capture", captureName);
    dev->setProperty("bufferSize", bufferSize);
    dev->setProperty("sampleRate", sampleRate);
    root->setProperty("devices", juce::var(dev));

    auto* keys = new juce::DynamicObject();
    keys->setProperty("sing", hotkeyVar(singKey));
    keys->setProperty("talk", hotkeyVar(talkKey));
    keys->setProperty("record", hotkeyVar(recordKey));
    root->setProperty("hotkeys", juce::var(keys));

    auto* rec = new juce::DynamicObject();
    rec->setProperty("folder", recordFolder);
    rec->setProperty("stems", recordStems);
    root->setProperty("record", juce::var(rec));

    auto* t = new juce::DynamicObject();
    t->setProperty("key", tune.key);
    t->setProperty("scale", (int) tune.scale);
    juce::String notes;
    for (bool b : tune.noteEnabled) notes << (b ? "1" : "0");
    t->setProperty("notes", notes);
    t->setProperty("retuneSpeed", tune.retuneSpeed);
    t->setProperty("humanize", tune.humanize);
    t->setProperty("flexTune", tune.flexTune);
    t->setProperty("naturalVibrato", tune.naturalVibrato);
    t->setProperty("transpose", tune.transpose);
    t->setProperty("detuneHz", tune.detuneHz);
    t->setProperty("voice", (int) tune.voice);
    t->setProperty("tracking", tune.tracking);
    t->setProperty("bypass", tune.bypass);
    t->setProperty("formant", tune.formant);
    t->setProperty("throat", tune.throat);
    root->setProperty("tune", juce::var(t));

    auto* voice = new juce::DynamicObject();
    voice->setProperty("reverb", reverb);
    voice->setProperty("micGainDb", micGainDb);
    voice->setProperty("voiceVolumeDb", voiceVolumeDb);
    voice->setProperty("gateThresholdDb", gateThresholdDb);
    voice->setProperty("harmony", harmony);
    juce::Array<juce::var> hv;
    for (const auto& h : harmonyVoices) {
        auto* o = new juce::DynamicObject();
        o->setProperty("on", h.enabled);
        o->setProperty("degrees", h.degrees);
        o->setProperty("levelDb", h.levelDb);
        o->setProperty("pan", h.pan);
        hv.add(juce::var(o));
    }
    voice->setProperty("harmonyVoices", hv);
    root->setProperty("voice", juce::var(voice));

    auto* vc = new juce::DynamicObject();
    vc->setProperty("preset", voicePreset);
    vc->setProperty("highVoice", voiceHigh);
    auto* adj = new juce::DynamicObject();
    for (const auto& [id, a] : voiceAdjust) {
        if (a.isDefault()) continue;
        auto* o = new juce::DynamicObject();
        o->setProperty("pitch", a.pitch);
        o->setProperty("throatScale", a.throatScale);
        adj->setProperty(juce::Identifier(id), juce::var(o));
    }
    vc->setProperty("adjust", juce::var(adj));
    root->setProperty("voiceChanger", juce::var(vc));

    auto* tn = new juce::DynamicObject();
    tn->setProperty("bypass", tone.bypass);
    tn->setProperty("autoLevel", tone.autoLevel);
    tn->setProperty("lowCutSlope", tone.lowCutSlope);
    tn->setProperty("tilt", toneTilt);
    juce::Array<juce::var> bands;
    for (const auto& b : tone.bands) {
        auto* o = new juce::DynamicObject();
        o->setProperty("on", b.on);
        o->setProperty("freq", b.freqHz);
        o->setProperty("gain", b.gainDb);
        o->setProperty("q", b.q);
        bands.add(juce::var(o));
    }
    tn->setProperty("bands", bands);
    root->setProperty("tone", juce::var(tn));

    auto* mon = new juce::DynamicObject();
    mon->setProperty("mrVolume", mrVolume);
    mon->setProperty("voiceOn", monitorVoiceOn);
    mon->setProperty("voiceVolume", monitorVoiceVolume);
    mon->setProperty("mrOn", monitorMrOn);
    mon->setProperty("mrMonitorVolume", monitorMrVolume);
    mon->setProperty("lastMrFile", lastMrFile);
    mon->setProperty("songId", currentSongId);
    mon->setProperty("harmonyTrackVolume", harmonyTrackVolume);
    mon->setProperty("loopApp", loopApp);
    mon->setProperty("loopVolume", loopVolume);
    mon->setProperty("loopInTalk", loopInTalk);
    mon->setProperty("loopOffsetMs", loopOffsetMs);
    root->setProperty("song", juce::var(mon));

    {   // 소리 길: buses and cells. The cells stored under the old keys above are written here too
        // (as mirrors) so the file reads as one table; on loading the old keys win.
        AppSettings m = *this;
        route::syncMirrors(m);
        auto* rt = new juce::DynamicObject();
        rt->setProperty("version", 1);
        auto* buses = new juce::DynamicObject();
        for (int b = 0; b < kRouteBuses; ++b) {
            auto* o = new juce::DynamicObject();
            o->setProperty("device", m.routing.bus[(size_t) b].device);
            o->setProperty("gain", m.routing.bus[(size_t) b].gain);
            o->setProperty("mute", m.routing.bus[(size_t) b].mute);
            buses->setProperty(route::busId(b), juce::var(o));
        }
        rt->setProperty("buses", juce::var(buses));
        auto* cells = new juce::DynamicObject();
        for (int src = 0; src < kRouteSrcs; ++src) {
            auto* row = new juce::DynamicObject();
            for (int b = 0; b < kRouteBuses; ++b) {
                auto* o = new juce::DynamicObject();
                o->setProperty("on", m.routing.cell[(size_t) src][(size_t) b].on);
                o->setProperty("gain", m.routing.cell[(size_t) src][(size_t) b].gain);
                row->setProperty(route::busId(b), juce::var(o));
            }
            cells->setProperty(route::srcId(src), juce::var(row));
        }
        rt->setProperty("cells", juce::var(cells));
        root->setProperty("routing", juce::var(rt));
    }

    auto* st = new juce::DynamicObject();
    st->setProperty("firstRunDone", firstRunDone);
    st->setProperty("measuredLoopMs", measuredLoopMs);
    root->setProperty("state", juce::var(st));

    auto* ui = new juce::DynamicObject();
    ui->setProperty("view", advancedView ? "advanced" : "simple");
    root->setProperty("ui", juce::var(ui));

    return juce::var(root);
}

template <typename T>
static T clampv(T v, T lo, T hi) { return juce::jlimit(lo, hi, v); }

AppSettings AppSettings::fromVar(const juce::var& v)
{
    AppSettings s;
    if (!v.isObject()) return s;

    const auto dev = v["devices"];
    // only shared WASAPI is offered: exclusive starved the callbacks (19-64 % delivered with the
    // Steam devices, 2026-12-03) and takes the microphone away from Discord/Sonar
    s.deviceType = AppSettings().deviceType;
    s.inputName = dev.getProperty("input", "").toString();
    s.outputName = dev.getProperty("output", "").toString();
    s.monitorName = dev.getProperty("monitor", "").toString();
    s.captureName = dev.getProperty("capture", "").toString();
    s.bufferSize = 0;  // not chosen in the UI any more; shared mode opens at the device period
    s.sampleRate = clampv((double) dev.getProperty("sampleRate", s.sampleRate), 8000.0, 384000.0);

    const auto keys = v["hotkeys"];
    s.singKey = hotkeyFrom(keys["sing"], s.singKey);
    s.talkKey = hotkeyFrom(keys["talk"], s.talkKey);
    s.recordKey = hotkeyFrom(keys["record"], s.recordKey);   // older files: F8

    const auto rec = v["record"];
    s.recordFolder = rec.getProperty("folder", "").toString();
    s.recordStems = (bool) rec.getProperty("stems", s.recordStems);

    const auto t = v["tune"];
    if (t.isObject()) {
        s.tune.key = clampv((int) t.getProperty("key", 0), 0, 11);
        s.tune.scale = (singdsp::Scale) clampv((int) t.getProperty("scale", 1), 0, 2);
        const auto notes = t.getProperty("notes", "").toString();
        if (notes.length() == 12)
            for (int i = 0; i < 12; ++i) s.tune.noteEnabled[(size_t) i] = notes[i] == '1';
        else
            singdsp::applyScale(s.tune);
        s.tune.retuneSpeed = clampv((float) (double) t.getProperty("retuneSpeed", 20.0), 0.0f, 400.0f);
        s.tune.humanize = clampv((float) (double) t.getProperty("humanize", 0.0), 0.0f, 100.0f);
        s.tune.flexTune = clampv((float) (double) t.getProperty("flexTune", 0.0), 0.0f, 100.0f);
        s.tune.naturalVibrato = clampv((float) (double) t.getProperty("naturalVibrato", 0.0), -12.0f, 12.0f);
        s.tune.transpose = clampv((int) t.getProperty("transpose", 0), -12, 12);
        s.tune.detuneHz = clampv((float) (double) t.getProperty("detuneHz", 440.0), 400.0f, 480.0f);
        s.tune.voice = (singdsp::VoiceType) clampv((int) t.getProperty("voice", 1), 0, 3);
        s.tune.tracking = clampv((float) (double) t.getProperty("tracking", 50.0), 0.0f, 100.0f);
        s.tune.bypass = (bool) t.getProperty("bypass", false);
        s.tune.formant = (bool) t.getProperty("formant", true);
        s.tune.throat = clampv((float) (double) t.getProperty("throat", 1.0), 0.5f, 2.0f);
    }

    const auto voice = v["voice"];
    s.reverb = clampv((float) (double) voice.getProperty("reverb", s.reverb), 0.0f, 1.0f);
    s.micGainDb = clampv((float) (double) voice.getProperty("micGainDb", 0.0), -24.0f, 12.0f);
    s.voiceVolumeDb = clampv((float) (double) voice.getProperty("voiceVolumeDb", 0.0), -24.0f, 6.0f);
    s.gateThresholdDb = clampv((float) (double) voice.getProperty("gateThresholdDb", s.gateThresholdDb), -90.0f, 0.0f);
    s.harmony = (bool) voice.getProperty("harmony", false);
    if (const auto* hv = voice.getProperty("harmonyVoices", {}).getArray()) {
        for (int i = 0; i < juce::jmin(2, hv->size()); ++i) {
            const auto& o = hv->getReference(i);
            auto& h = s.harmonyVoices[(size_t) i];
            h.enabled = (bool) o.getProperty("on", h.enabled);
            h.degrees = validDegrees((int) o.getProperty("degrees", h.degrees));
            h.levelDb = clampv((float) (double) o.getProperty("levelDb", h.levelDb), -30.0f, 0.0f);
            h.pan = clampv((float) (double) o.getProperty("pan", h.pan), -1.0f, 1.0f);
        }
    }

    // voice changer: no entry or an unknown preset -> the original voice
    const auto vc = v["voiceChanger"];
    s.voicePreset = voicePresets()[(size_t) voicePresetIndex(vc.getProperty("preset", "original").toString())].id;
    s.voiceHigh = (bool) vc.getProperty("highVoice", false);
    if (auto* adj = vc.getProperty("adjust", {}).getDynamicObject()) {
        for (const auto& prop : adj->getProperties()) {
            const auto id = prop.name.toString();
            if (voicePresetIndex(id) == 0) continue;   // unknown or "original": nothing to adjust
            VoiceAdjust a;
            a.pitch = clampv((int) prop.value.getProperty("pitch", 0), -12, 12);
            // 굵기 is relative to the preset ("throat" absolute values of the unreleased first build are not read)
            const float ts = (float) (double) prop.value.getProperty("throatScale", 1.0);
            a.throatScale = std::isfinite(ts) ? clampv(ts, 0.5f, 2.0f) : 1.0f;
            if (!a.isDefault()) s.voiceAdjust[id] = a;
        }
    }

    // 목소리 톤: no entry (older files) = the defaults, which change nothing
    const auto tn = v["tone"];
    if (tn.isObject()) {
        s.tone.bypass = (bool) tn.getProperty("bypass", false);
        s.tone.autoLevel = (bool) tn.getProperty("autoLevel", true);
        s.tone.lowCutSlope = (int) tn.getProperty("lowCutSlope", 12);
        const float tilt = (float) (double) tn.getProperty("tilt", 0.0);
        s.toneTilt = std::isfinite(tilt) ? clampv(tilt, -10.0f, 10.0f) : 0.0f;
        if (const auto* arr = tn.getProperty("bands", {}).getArray()) {
            for (int i = 0; i < juce::jmin((int) s.tone.bands.size(), arr->size()); ++i) {
                const auto& o = arr->getReference(i);
                auto& b = s.tone.bands[(size_t) i];
                b.on = (bool) o.getProperty("on", b.on);
                b.freqHz = (float) (double) o.getProperty("freq", b.freqHz);
                b.gainDb = (float) (double) o.getProperty("gain", b.gainDb);
                b.q = (float) (double) o.getProperty("q", b.q);
            }
        }
        s.tone.clamp();
    }

    const auto song = v["song"];
    s.mrVolume = clampv((float) (double) song.getProperty("mrVolume", s.mrVolume), 0.0f, 1.0f);
    s.monitorVoiceOn = (bool) song.getProperty("voiceOn", s.monitorVoiceOn);
    s.monitorVoiceVolume = clampv((float) (double) song.getProperty("voiceVolume", s.monitorVoiceVolume), 0.0f, 1.0f);
    s.monitorMrOn = (bool) song.getProperty("mrOn", s.monitorMrOn);
    s.monitorMrVolume = clampv((float) (double) song.getProperty("mrMonitorVolume", s.monitorMrVolume), 0.0f, 1.0f);
    s.lastMrFile = song.getProperty("lastMrFile", "").toString();
    s.currentSongId = song.getProperty("songId", "").toString();
    s.harmonyTrackVolume = clampv((float) (double) song.getProperty("harmonyTrackVolume", s.harmonyTrackVolume), 0.0f, 1.0f);
    s.loopApp = song.getProperty("loopApp", "").toString();
    s.loopVolume = clampv((float) (double) song.getProperty("loopVolume", s.loopVolume), 0.0f, 1.0f);
    s.loopInTalk = (bool) song.getProperty("loopInTalk", false);
    s.loopOffsetMs = clampv((float) (double) song.getProperty("loopOffsetMs", 0.0), -200.0f, 200.0f);

    const auto st = v["state"];
    s.firstRunDone = (bool) st.getProperty("firstRunDone", false);
    s.measuredLoopMs = (double) st.getProperty("measuredLoopMs", -1.0);
    // 심플 / 고급 (a file without it, 0.4.x or older: 심플)
    s.advancedView = v["ui"].getProperty("view", "simple").toString() == "advanced";

    // 소리 길. A file without it (0.4.x or older): every new value as the old app behaved
    const auto rt = v["routing"];
    if (!rt.isObject()) {
        route::migrateFromLegacy(s);
    } else {
        const auto buses = rt["buses"];
        for (int b = 0; b < kRouteBuses; ++b) {
            const auto o = buses[route::busId(b)];
            if (!o.isObject()) continue;
            auto& x = s.routing.bus[(size_t) b];
            x.device = o.getProperty("device", x.device).toString();
            x.gain = clampv((float) (double) o.getProperty("gain", x.gain), 0.0f, 2.0f);
            x.mute = (bool) o.getProperty("mute", x.mute);
        }
        const auto cells = rt["cells"];
        for (int src = 0; src < kRouteSrcs; ++src) {
            const auto row = cells[route::srcId(src)];
            for (int b = 0; b < kRouteBuses; ++b) {
                const auto o = row[route::busId(b)];
                if (!o.isObject()) continue;
                auto& c = s.routing.cell[(size_t) src][(size_t) b];
                c.on = (bool) o.getProperty("on", c.on);
                c.gain = clampv((float) (double) o.getProperty("gain", c.gain), 0.0f, route::cellMaxGain(src, b));
            }
        }
        route::followLegacyMonitorMr(s);   // an older app changed "MR 듣기": the harmony track follows
        route::syncMirrors(s);             // the old keys win over their mirrors
    }
    return s;
}

bool AppSettings::saveTo(const juce::File& f) const
{
    if (!f.getParentDirectory().createDirectory()) return false;
    const auto text = juce::JSON::toString(toVar(), false);
    // write to a temp file first so a crash never leaves a half-written file
    auto tmp = f.getSiblingFile(f.getFileName() + ".tmp");
    if (!tmp.replaceWithText(text, false, false, "\n")) return false;
    return tmp.moveFileTo(f);
}

AppSettings AppSettings::loadFrom(const juce::File& f, bool* ok)
{
    if (ok) *ok = false;
    if (!f.existsAsFile()) return {};
    juce::var v;
    if (juce::JSON::parse(f.loadFileAsString(), v).failed()) return {};
    if (ok) *ok = v.isObject();
    return fromVar(v);
}

static juce::File& dataDirOverride()
{
    static juce::File dir;
    return dir;
}

void AppSettings::setDataDirForTest(const juce::File& dir) { dataDirOverride() = dir; }

juce::File AppSettings::defaultFile()
{
    if (dataDirOverride() != juce::File()) return dataDirOverride().getChildFile("settings.json");
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("SingMode").getChildFile("settings.json");
}

static bool feq(float a, float b) { return std::abs(a - b) < 1.0e-4f; }

bool AppSettings::operator==(const AppSettings& o) const
{
    const auto& a = tune;
    const auto& b = o.tune;
    const bool tuneEq = a.key == b.key && a.scale == b.scale && a.noteEnabled == b.noteEnabled
        && feq(a.retuneSpeed, b.retuneSpeed) && feq(a.humanize, b.humanize) && feq(a.flexTune, b.flexTune)
        && feq(a.naturalVibrato, b.naturalVibrato) && a.transpose == b.transpose && feq(a.detuneHz, b.detuneHz)
        && a.voice == b.voice && feq(a.tracking, b.tracking) && a.bypass == b.bypass
        && a.formant == b.formant && feq(a.throat, b.throat);
    bool harmEq = true;
    for (size_t i = 0; i < 2; ++i) {
        const auto& x = harmonyVoices[i];
        const auto& y = o.harmonyVoices[i];
        harmEq = harmEq && x.enabled == y.enabled && x.degrees == y.degrees && feq(x.levelDb, y.levelDb) && feq(x.pan, y.pan);
    }

    bool toneEq = tone.bypass == o.tone.bypass && tone.autoLevel == o.tone.autoLevel && tone.lowCutSlope == o.tone.lowCutSlope
        && feq(toneTilt, o.toneTilt);
    for (size_t i = 0; i < tone.bands.size(); ++i) {
        const auto& x = tone.bands[i];
        const auto& y = o.tone.bands[i];
        toneEq = toneEq && x.on == y.on && feq(x.freqHz, y.freqHz) && feq(x.gainDb, y.gainDb) && feq(x.q, y.q);
    }

    return tuneEq && harmEq && toneEq && currentSongId == o.currentSongId && feq(harmonyTrackVolume, o.harmonyTrackVolume)
        && loopApp == o.loopApp && feq(loopVolume, o.loopVolume) && loopInTalk == o.loopInTalk
        && feq(loopOffsetMs, o.loopOffsetMs) && deviceType == o.deviceType && inputName == o.inputName && outputName == o.outputName
        && monitorName == o.monitorName && captureName == o.captureName && bufferSize == o.bufferSize
        && std::abs(sampleRate - o.sampleRate) < 1.0e-6 && singKey == o.singKey && talkKey == o.talkKey
        && recordKey == o.recordKey && recordFolder == o.recordFolder && recordStems == o.recordStems
        && feq(reverb, o.reverb) && feq(micGainDb, o.micGainDb) && feq(voiceVolumeDb, o.voiceVolumeDb) && feq(gateThresholdDb, o.gateThresholdDb) && harmony == o.harmony
        && voicePreset == o.voicePreset && voiceHigh == o.voiceHigh && voiceAdjust == o.voiceAdjust
        && feq(mrVolume, o.mrVolume) && monitorVoiceOn == o.monitorVoiceOn
        && feq(monitorVoiceVolume, o.monitorVoiceVolume) && monitorMrOn == o.monitorMrOn
        && feq(monitorMrVolume, o.monitorMrVolume) && lastMrFile == o.lastMrFile
        && firstRunDone == o.firstRunDone && advancedView == o.advancedView && std::abs(measuredLoopMs - o.measuredLoopMs) < 1.0e-6
        && route::sameRouting(routing, o.routing);
}

}  // namespace sm
