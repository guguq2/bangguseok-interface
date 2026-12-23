// Hotkeys.h - system-wide hotkeys (Win32 RegisterHotKey on a message-only window).
// They fire on the message thread even while a full-screen game has focus.
#pragma once

#include "core/Settings.h"

#include <functional>

namespace sm {

class Hotkeys {
public:
    Hotkeys();
    ~Hotkeys();

    // returns "" or a short Korean problem with the sing / talk keys (e.g. key already taken).
    // A problem with the record key alone is not returned: see recordProblem().
    juce::String setKeys(const Hotkey& sing, const Hotkey& talk, const Hotkey& record = {});
    // "" or one short line about the record key after setKeys (for the main window's record row)
    const juce::String& recordProblem() const { return recProblem; }
    // what setKeys reports, from what it could register (no Win32 calls; unit-tested).
    // Returns the sing / talk problem; recordNote gets the record key's own line.
    static juce::String outcome(const Hotkey& sing, const Hotkey& talk, const Hotkey& record, bool singOk, bool talkOk, bool recordOk,
                                juce::String& recordNote);
    // which keys setKeys registers (no Win32 calls; unit-tested): "" or the one-line conflict
    static juce::String plan(const Hotkey& sing, const Hotkey& talk, const Hotkey& record, bool& useModeKeys, bool& useRecordKey);
    void clear();
    bool registered(int id) const;          // 1 = sing key, 2 = talk key, 3 = record key
    void* windowHandle() const;             // message-only window that receives WM_HOTKEY

    std::function<void(int id)> onHotkey;  // id: 1 = sing, 2 = talk, 3 = record start/stop

    static juce::StringArray keyChoices();          // display names
    static int keyChoiceToVk(int index);            // index into keyChoices()
    static int vkToKeyChoice(int vk);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    juce::String recProblem;
};

}  // namespace sm
