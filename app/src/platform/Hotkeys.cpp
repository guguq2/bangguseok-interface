#include "platform/Hotkeys.h"

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>

#ifndef MOD_NOREPEAT
 #define MOD_NOREPEAT 0x4000
#endif

namespace sm {

static const int kChoiceVks[] = {
    VK_F1, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_F12,
    VK_PAUSE, VK_SCROLL, VK_INSERT, VK_HOME, VK_END, VK_PRIOR, VK_NEXT,
    VK_NUMPAD0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9,
};

juce::StringArray Hotkeys::keyChoices()
{
    juce::StringArray s;
    for (int vk : kChoiceVks) s.add(hotkeyToText({ vk, 0 }));
    return s;
}

int Hotkeys::keyChoiceToVk(int index)
{
    return juce::isPositiveAndBelow(index, (int) std::size(kChoiceVks)) ? kChoiceVks[index] : VK_F9;
}

int Hotkeys::vkToKeyChoice(int vk)
{
    for (int i = 0; i < (int) std::size(kChoiceVks); ++i)
        if (kChoiceVks[i] == vk) return i;
    return -1;
}

struct Hotkeys::Impl {
    HWND hwnd = nullptr;
    Hotkeys* owner = nullptr;
    bool reg1 = false, reg2 = false, reg3 = false;

    static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_HOTKEY) {
            auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
            if (self != nullptr && self->owner != nullptr && self->owner->onHotkey)
                self->owner->onHotkey((int) wp);
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    Impl(Hotkeys* o) : owner(o)
    {
        static const wchar_t* cls = L"SingModeHotkeyWindow";
        WNDCLASSW wc {};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = cls;
        RegisterClassW(&wc);  // fails harmlessly if already registered
        hwnd = CreateWindowExW(0, cls, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        if (hwnd != nullptr) SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR) this);
    }

    ~Impl()
    {
        unregister();
        if (hwnd != nullptr) DestroyWindow(hwnd);
    }

    void unregister()
    {
        if (hwnd == nullptr) return;
        if (reg1) UnregisterHotKey(hwnd, 1);
        if (reg2) UnregisterHotKey(hwnd, 2);
        if (reg3) UnregisterHotKey(hwnd, 3);
        reg1 = reg2 = reg3 = false;
    }
};

Hotkeys::Hotkeys() : impl(std::make_unique<Impl>(this)) {}
Hotkeys::~Hotkeys() = default;

void Hotkeys::clear() { impl->unregister(); }
bool Hotkeys::registered(int id) const
{
    return id == 1 ? impl->reg1 : (id == 2 ? impl->reg2 : (id == 3 ? impl->reg3 : false));
}
void* Hotkeys::windowHandle() const { return impl->hwnd; }

juce::String Hotkeys::plan(const Hotkey& sing, const Hotkey& talk, const Hotkey& record, bool& useModeKeys, bool& useRecordKey)
{
    // the mode keys work as before; a record key that repeats one of them is left off, never the mode keys
    useModeKeys = !(sing == talk);
    useRecordKey = record.vk != 0 && !(record == sing) && !(record == talk);
    if (!useModeKeys) return K("두 단축키가 같습니다");
    if (record.vk != 0 && !useRecordKey) return K("녹음 단축키가 노래·말 단축키와 같아 녹음 키는 꺼 두었습니다");
    return {};
}

juce::String Hotkeys::outcome(const Hotkey& sing, const Hotkey& talk, const Hotkey& record, bool singOk, bool talkOk, bool recordOk,
                              juce::String& recordNote)
{
    bool modeKeys = false, recordKey = false;
    plan(sing, talk, record, modeKeys, recordKey);
    recordNote = {};
    if (record.vk != 0 && !recordKey) recordNote = K("녹음 키가 노래·말 키와 같아 꺼 두었어요");
    else if (recordKey && !recordOk) recordNote = hotkeyToText(record) + K(" 키를 다른 프로그램이 쓰고 있어요");

    if (!modeKeys) return K("두 단축키가 같습니다");
    juce::StringArray problems;
    if (!singOk) problems.add(hotkeyToText(sing));
    if (!talkOk) problems.add(hotkeyToText(talk));
    if (problems.isEmpty()) return {};
    return problems.joinIntoString(", ") + K(" 키를 다른 프로그램이 쓰고 있습니다");
}

juce::String Hotkeys::setKeys(const Hotkey& sing, const Hotkey& talk, const Hotkey& record)
{
    impl->unregister();
    recProblem = {};
    if (impl->hwnd == nullptr) return K("단축키 창을 만들 수 없습니다");
    bool modeKeys = false, recordKey = false;
    plan(sing, talk, record, modeKeys, recordKey);

    if (modeKeys) {
        impl->reg1 = RegisterHotKey(impl->hwnd, 1, (UINT) sing.mods | MOD_NOREPEAT, (UINT) sing.vk) != 0;
        impl->reg2 = RegisterHotKey(impl->hwnd, 2, (UINT) talk.mods | MOD_NOREPEAT, (UINT) talk.vk) != 0;
    }
    if (recordKey) impl->reg3 = RegisterHotKey(impl->hwnd, 3, (UINT) record.mods | MOD_NOREPEAT, (UINT) record.vk) != 0;
    return outcome(sing, talk, record, impl->reg1, impl->reg2, impl->reg3, recProblem);
}
}  // namespace sm
