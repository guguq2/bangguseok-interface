#include "core/Routing.h"
#include "core/Settings.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

namespace sm {

Routing::Routing()
{
    for (auto& row : cell)
        for (auto& c : row) c = RouteCell { false, 1.0f };
    // B1 (the send): voice, MR, harmony track and the program's sound, as before
    cell[SrcVoice][BusB1].on = true;
    cell[SrcMr][BusB1] = { true, 0.80f };      // mirror of mrVolume
    cell[SrcHarm][BusB1] = { true, 1.0f };     // the song's harmony track volume is its own fader (harmonyTrackVolume)
    cell[SrcProg][BusB1] = { true, 0.80f };    // mirror of loopVolume
    // A1 (the old "듣는 곳"): voice and MR at about -12 dB (mirrors of the monitor keys); the harmony
    // track follows the MR (as before); the program's sound is not on it (the user already hears it)
    cell[SrcVoice][BusA1] = { true, 0.25f };
    cell[SrcMr][BusA1] = { true, 0.25f };
    cell[SrcHarm][BusA1] = { true, 0.25f };
    // A2: a new bus starts with every cell off (a speaker must never get the voice by surprise), at the
    // same levels as A1 so switching a cell on gives what A1 gives
    cell[SrcVoice][BusA2] = { false, 0.25f };
    cell[SrcMr][BusA2] = { false, 0.25f };
    cell[SrcHarm][BusA2] = { false, 0.25f };
}

namespace route {

const char* busId(int b)
{
    static const char* ids[kRouteBuses] = { "A1", "A2", "B1" };
    return juce::isPositiveAndBelow(b, (int) kRouteBuses) ? ids[b] : "?";
}

juce::String busName(int b)
{
    switch (b) {
        case BusA1: return K("A1 듣기");
        case BusA2: return K("A2 듣기");
        case BusB1: return K("B1 보내기");
        default: return {};
    }
}

const char* srcId(int s)
{
    static const char* ids[kRouteSrcs] = { "voice", "mr", "harm", "prog" };
    return juce::isPositiveAndBelow(s, (int) kRouteSrcs) ? ids[s] : "?";
}

juce::String srcName(int s)
{
    switch (s) {
        case SrcVoice: return K("내 목소리");
        case SrcMr: return K("반주(MR)");
        case SrcHarm: return K("화음 트랙");
        case SrcProg: return K("잡은 소리");
        default: return {};
    }
}

bool isSend(int bus) { return bus == BusB1; }

juce::String busDevice(const AppSettings& s, int bus)
{
    switch (bus) {
        case BusB1: return s.outputName;
        case BusA1: return s.monitorName;
        default: return juce::isPositiveAndBelow(bus, (int) kRouteBuses) ? s.routing.bus[(size_t) bus].device : juce::String();
    }
}

void setBusDevice(AppSettings& s, int bus, const juce::String& name)
{
    if (!juce::isPositiveAndBelow(bus, (int) kRouteBuses)) return;
    if (bus == BusB1) s.outputName = name;
    else if (bus == BusA1) s.monitorName = name;
    s.routing.bus[(size_t) bus].device = name;   // mirror (A2: the storage)
}

static RouteCell& cellRef(AppSettings& s, int src, int bus) { return s.routing.cell[(size_t) src][(size_t) bus]; }
static const RouteCell& cellRef(const AppSettings& s, int src, int bus) { return s.routing.cell[(size_t) src][(size_t) bus]; }
static bool valid(int src, int bus) { return juce::isPositiveAndBelow(src, (int) kRouteSrcs) && juce::isPositiveAndBelow(bus, (int) kRouteBuses); }

bool cellOn(const AppSettings& s, int src, int bus)
{
    if (!valid(src, bus)) return false;
    if (bus == BusA1 && src == SrcVoice) return s.monitorVoiceOn;
    if (bus == BusA1 && src == SrcMr) return s.monitorMrOn;
    return cellRef(s, src, bus).on;
}

float cellGain(const AppSettings& s, int src, int bus)
{
    if (!valid(src, bus)) return 0.0f;
    if (bus == BusB1 && src == SrcVoice) return juce::Decibels::decibelsToGain(juce::jlimit(-24.0f, 6.0f, s.voiceVolumeDb));
    if (bus == BusB1 && src == SrcMr) return s.mrVolume;
    if (bus == BusB1 && src == SrcProg) return s.loopVolume;
    if (bus == BusA1 && src == SrcVoice) return s.monitorVoiceVolume;
    if (bus == BusA1 && src == SrcMr) return s.monitorMrVolume;
    return cellRef(s, src, bus).gain;
}

void setCellOn(AppSettings& s, int src, int bus, bool on)
{
    if (!valid(src, bus)) return;
    if (bus == BusA1 && src == SrcVoice) s.monitorVoiceOn = on;
    if (bus == BusA1 && src == SrcMr) s.monitorMrOn = on;
    cellRef(s, src, bus).on = on;
}

bool mrRowOn(const AppSettings& s, int bus) { return cellOn(s, SrcMr, bus); }

void setMrRowOn(AppSettings& s, int bus, bool on)
{
    setCellOn(s, SrcMr, bus, on);
    setCellOn(s, SrcHarm, bus, on);
}

void setMrRowGain(AppSettings& s, int bus, float g)
{
    setCellGain(s, SrcMr, bus, g);
    if (!isSend(bus)) setCellGain(s, SrcHarm, bus, g);
}

float cellMinDb(int src, int bus) { return (src == SrcVoice && bus == BusB1) ? -24.0f : -60.0f; }
float cellMaxDb(int src, int bus) { return (src == SrcVoice && bus == BusB1) ? 6.0f : 0.0f; }   // the old 목소리 control went to +6 dB

void setCellGain(AppSettings& s, int src, int bus, float g)
{
    if (!valid(src, bus)) return;
    const float maxG = juce::Decibels::decibelsToGain(cellMaxDb(src, bus));
    g = juce::jlimit(0.0f, maxG, std::isfinite(g) ? g : 0.0f);
    if (bus == BusB1 && src == SrcVoice) {
        s.voiceVolumeDb = juce::jlimit(-24.0f, 6.0f, juce::Decibels::gainToDecibels(g, -24.0f));
        g = juce::Decibels::decibelsToGain(s.voiceVolumeDb);
    } else if (bus == BusB1 && src == SrcMr) s.mrVolume = g;
    else if (bus == BusB1 && src == SrcProg) s.loopVolume = g;
    else if (bus == BusA1 && src == SrcVoice) s.monitorVoiceVolume = g;
    else if (bus == BusA1 && src == SrcMr) s.monitorMrVolume = g;
    cellRef(s, src, bus).gain = g;
}

float busGain(const AppSettings& s, int bus) { return juce::isPositiveAndBelow(bus, (int) kRouteBuses) ? s.routing.bus[(size_t) bus].gain : 1.0f; }
bool busMute(const AppSettings& s, int bus) { return juce::isPositiveAndBelow(bus, (int) kRouteBuses) && s.routing.bus[(size_t) bus].mute; }

void setBusGain(AppSettings& s, int bus, float g)
{
    if (!juce::isPositiveAndBelow(bus, (int) kRouteBuses)) return;
    s.routing.bus[(size_t) bus].gain = juce::jlimit(0.0f, 2.0f, std::isfinite(g) ? g : 1.0f);   // up to +6 dB
}

void setBusMute(AppSettings& s, int bus, bool m)
{
    if (juce::isPositiveAndBelow(bus, (int) kRouteBuses)) s.routing.bus[(size_t) bus].mute = m;
}

void syncMirrors(AppSettings& s)
{
    // mirrors of the old keys (the old keys stay the storage)
    s.routing.bus[BusB1].device = s.outputName;
    s.routing.bus[BusA1].device = s.monitorName;
    s.routing.cell[SrcVoice][BusB1].gain = juce::Decibels::decibelsToGain(juce::jlimit(-24.0f, 6.0f, s.voiceVolumeDb));
    s.routing.cell[SrcMr][BusB1].gain = s.mrVolume;
    s.routing.cell[SrcProg][BusB1].gain = s.loopVolume;
    s.routing.cell[SrcVoice][BusA1] = { s.monitorVoiceOn, s.monitorVoiceVolume };
    s.routing.cell[SrcMr][BusA1] = { s.monitorMrOn, s.monitorMrVolume };
}

static bool legacyBacked(int src, int bus)
{
    return (bus == BusB1 && (src == SrcVoice || src == SrcMr || src == SrcProg)) || (bus == BusA1 && (src == SrcVoice || src == SrcMr));
}

bool sameRouting(const Routing& a, const Routing& b)
{
    for (int k = 0; k < kRouteBuses; ++k) {
        const auto &x = a.bus[(size_t) k], &y = b.bus[(size_t) k];
        if (x.gain != y.gain || x.mute != y.mute) return false;
        if (k != BusA1 && k != BusB1 && x.device != y.device) return false;
    }
    for (int src = 0; src < kRouteSrcs; ++src)
        for (int k = 0; k < kRouteBuses; ++k) {
            const auto &x = a.cell[(size_t) src][(size_t) k], &y = b.cell[(size_t) src][(size_t) k];
            if (legacyBacked(src, k)) {
                if (k == BusB1 && x.on != y.on) return false;   // the B1 switches are new values
                continue;
            }
            if (!(x == y)) return false;
        }
    return true;
}

void migrateFromLegacy(AppSettings& s)
{
    syncMirrors(s);
    // the harmony track on the old monitor followed the MR switch and volume
    s.routing.cell[SrcHarm][BusA1] = { s.monitorMrOn, s.monitorMrVolume };
}

int busRank(int bus) { return bus == BusB1 ? 0 : (bus == BusA1 ? 1 : 2); }

int ownerAbove(const AppSettings& s, int bus, const juce::String& name)
{
    if (name.isEmpty() || !juce::isPositiveAndBelow(bus, (int) kRouteBuses)) return -1;
    // B1 keeps its device; then A1, A2 in order
    static const int order[kRouteBuses] = { BusB1, BusA1, BusA2 };
    for (int k : order) {
        if (k == bus) return -1;
        if (busDevice(s, k) == name) return k;
    }
    return -1;
}

int duplicateOf(const AppSettings& s, int bus) { return ownerAbove(s, bus, busDevice(s, bus)); }

juce::String usedByText(int ownerBus) { return juce::String(busId(ownerBus)) + K("에서 사용 중"); }

bool pickDevice(AppSettings& s, int bus, const juce::String& name)
{
    if (!juce::isPositiveAndBelow(bus, (int) kRouteBuses)) return false;
    if (ownerAbove(s, bus, name) >= 0) return false;
    setBusDevice(s, bus, name);
    return true;
}

void followLegacyMonitorMr(AppSettings& s)
{
    const auto& mirror = s.routing.cell[SrcMr][BusA1];
    if (mirror.on != s.monitorMrOn || mirror.gain != s.monitorMrVolume)
        s.routing.cell[SrcHarm][BusA1] = { s.monitorMrOn, s.monitorMrVolume };
}

float cellMaxGain(int src, int bus) { return juce::Decibels::decibelsToGain(cellMaxDb(src, bus)); }

juce::String withoutNumberPrefix(const juce::String& name)
{
    // "2- 헤드폰" -> "헤드폰"; Windows adds "<n>- " when the same model is plugged in
    // again elsewhere. Only digits followed by "- " at the very start count.
    int i = 0;
    while (i < name.length() && juce::CharacterFunctions::isDigit(name[i])) ++i;
    if (i > 0 && i + 1 < name.length() && name[i] == '-' && name[i + 1] == ' ') return name.substring(i + 2);
    return name;
}

juce::String matchDeviceName(const juce::String& saved, const juce::StringArray& available)
{
    if (saved.isEmpty()) return {};
    if (available.contains(saved)) return saved;
    const auto bare = withoutNumberPrefix(saved);
    juce::String found;
    int matches = 0;
    for (auto& n : available)
        if (withoutNumberPrefix(n) == bare) { found = n; ++matches; }
    return matches == 1 ? found : juce::String();   // two candidates: do not guess
}

}  // namespace route
}  // namespace sm
