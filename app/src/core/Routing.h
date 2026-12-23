// Routing.h - 소리 길: which source goes to which output bus, Voicemeeter style (A1 · A2 · B1).
//   buses   A1, A2 = outputs the user hears (headphones, speakers), B1 = the send (virtual cable).
//           B1 is the clock master (it shares one device with the microphone, exactly as before);
//           A buses are separately clocked devices fed through a DriftBridge each.
//   sources 내 목소리 (processed voice, harmony included), 반주 (MR), 화음 트랙 (the song's recorded
//           harmony track), 잡은 소리 (one program's sound, process loop-back).
// Storage: the cells that existed before keep their old settings keys as their storage, so an old
// settings.json loads with exactly the same sound and an older app still reads its own values:
//   voice -> B1 = voiceVolumeDb        MR -> B1 = mrVolume          program -> B1 = loopVolume
//   voice -> A1 = monitorVoiceOn/Volume MR -> A1 = monitorMrOn/Volume
//   bus devices: B1 = outputName, A1 = monitorName, A2 = routing.bus[A2].device
// Every other cell, the on switches of the B1 cells and the bus masters live in AppSettings::routing.
// Always go through the functions below (they know which value is stored where).
#pragma once

#include <juce_core/juce_core.h>

#include <array>

namespace sm {

struct AppSettings;

enum RouteSrc { SrcVoice = 0, SrcMr, SrcHarm, SrcProg, kRouteSrcs };
// to add a bus (e.g. B2): one enum entry before kRouteBuses, its name in busId()/busName(), its device
// storage in busDevice()/setBusDevice(), and (if it is a send) a decision on which device drives the clock
enum RouteBus { BusA1 = 0, BusA2, BusB1, kRouteBuses };

struct RouteCell {
    bool on = false;
    float gain = 1.0f;   // linear; the screen shows dB
    bool operator==(const RouteCell& o) const { return on == o.on && gain == o.gain; }
};

struct RouteBusSetting {
    juce::String device;   // only used for buses without an old key (A2)
    float gain = 1.0f;     // master, linear
    bool mute = false;
    bool operator==(const RouteBusSetting& o) const { return device == o.device && gain == o.gain && mute == o.mute; }
};

struct Routing {
    std::array<RouteBusSetting, kRouteBuses> bus;
    std::array<std::array<RouteCell, kRouteBuses>, kRouteSrcs> cell;   // [src][bus]
    Routing();
};

namespace route {

const char* busId(int bus);              // "A1", "A2", "B1"
juce::String busName(int bus);           // "A1 듣기", "A2 듣기", "B1 보내기"
const char* srcId(int src);              // "voice", "mr", "harm", "prog"
juce::String srcName(int src);           // "내 목소리", "반주(MR)", "화음 트랙", "잡은 소리"
bool isSend(int bus);                    // B1

juce::String busDevice(const AppSettings& s, int bus);
void setBusDevice(AppSettings& s, int bus, const juce::String& name);
bool cellOn(const AppSettings& s, int src, int bus);
float cellGain(const AppSettings& s, int src, int bus);
void setCellOn(AppSettings& s, int src, int bus, bool on);
void setCellGain(AppSettings& s, int src, int bus, float linear);
// the simple screen's "반주(MR)" row: MR and the harmony track together. On / off moves both cells;
// the level moves both on the A buses (as the old "MR 듣기" did) and only the MR on B1 (the send's
// harmony track has its own fader, as before)
bool mrRowOn(const AppSettings& s, int bus);
void setMrRowOn(AppSettings& s, int bus, bool on);
void setMrRowGain(AppSettings& s, int bus, float linear);
// dB range of a cell's level (the old controls' ranges are kept for their cells)
float cellMinDb(int src, int bus);
float cellMaxDb(int src, int bus);
float busGain(const AppSettings& s, int bus);
bool busMute(const AppSettings& s, int bus);
void setBusGain(AppSettings& s, int bus, float linear);
void setBusMute(AppSettings& s, int bus, bool mute);

// settings.json without a "routing" object (made by 0.4.x or earlier): the new cells that must copy
// an old behaviour. Today: the harmony track on A1 followed the "MR 듣기" switch and volume.
void migrateFromLegacy(AppSettings& s);
// copies the old keys into their mirrors in AppSettings::routing (after loading, before saving)
void syncMirrors(AppSettings& s);
// equal routing, not counting the mirrors of values stored under the old keys (those are compared there)
bool sameRouting(const Routing& a, const Routing& b);

// ---- pure checks (no devices): the device each bus may really open
// a bus device that is also chosen on an earlier bus (B1 first, then A1, A2) is not opened twice
// returns the bus that already has it, or -1
int duplicateOf(const AppSettings& s, int bus);
// the order buses keep a device in: B1 0, A1 1, A2 2 (lower = keeps it)
int busRank(int bus);
// the bus before `bus` (in that order) that already has `name`, or -1
int ownerAbove(const AppSettings& s, int bus, const juce::String& name);
// "B1에서 사용 중" (shown next to a device another bus has)
juce::String usedByText(int ownerBus);
// the user picks `name` for `bus`: refused (false, nothing changes) when a bus before it has that device;
// never changes another bus
bool pickDevice(AppSettings& s, int bus, const juce::String& name);
// after loading a file whose old "MR 듣기" keys differ from their mirror (an older app changed them):
// the harmony track on A1 follows them again, as it always did. Call before syncMirrors.
void followLegacyMonitorMr(AppSettings& s);
// the largest gain a cell may have (the UI's range: +6 dB only for the voice on B1)
float cellMaxGain(int src, int bus);
// the same device after Windows renumbered it ("2- 헤드폰" <-> "헤드폰"): exact name
// first, then the name without a leading "<digits>- "; "" when none
juce::String matchDeviceName(const juce::String& saved, const juce::StringArray& available);
juce::String withoutNumberPrefix(const juce::String& name);

}  // namespace route
}  // namespace sm
