#include "platform/Win32Util.h"

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <shellapi.h>
#include <psapi.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

namespace sm::win {

ProcessMemory processMemory()
{
    PROCESS_MEMORY_COUNTERS_EX pmc {};
    pmc.cb = sizeof(pmc);
    ProcessMemory m;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        constexpr double mb = 1024.0 * 1024.0;
        m.privateMB = (double) pmc.PrivateUsage / mb;
        m.peakPrivateMB = (double) pmc.PeakPagefileUsage / mb;
        m.workingSetMB = (double) pmc.WorkingSetSize / mb;
        m.peakWorkingSetMB = (double) pmc.PeakWorkingSetSize / mb;
    }
    return m;
}

void writeStdout(const juce::String& text)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h == nullptr || h == INVALID_HANDLE_VALUE)
            h = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    if (h == nullptr || h == INVALID_HANDLE_VALUE) return;

    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) {  // real console: write UTF-16 so any code page shows it right
        const auto w = text.toWideCharPointer();
        DWORD written = 0;
        WriteConsoleW(h, w, (DWORD) wcslen(w), &written, nullptr);
    } else {                        // pipe / file: raw UTF-8 bytes
        const auto utf8 = text.toRawUTF8();
        DWORD written = 0;
        WriteFile(h, utf8, (DWORD) strlen(utf8), &written, nullptr);
    }
}

void useDarkTitleBar(void* nativeHandle)
{
    if (nativeHandle == nullptr) return;
    BOOL on = TRUE;
    DwmSetWindowAttribute((HWND) nativeHandle, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof(on));
}

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

static juce::String processName(DWORD pid)
{
    juce::String name;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH] {};
        DWORD len = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buf, &len)) name = juce::File(juce::String(buf)).getFileName();
        CloseHandle(h);
    }
    return name.isNotEmpty() ? name : juce::String("?");
}

juce::StringArray activeSessionsOnEndpoint(const juce::String& deviceName, bool captureEndpoint)
{
    juce::StringArray found;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        // PKEY_Device_FriendlyName
        static const PROPERTYKEY kFriendly = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
        ComPtr<IMMDeviceEnumerator> en;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**) &en)))
            found.add("error: no device enumerator");
        ComPtr<IMMDeviceCollection> col;
        UINT count = 0;
        if (en && SUCCEEDED(en->EnumAudioEndpoints(captureEndpoint ? eCapture : eRender, DEVICE_STATE_ACTIVE, &col)))
            col->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(col->Item(i, &dev))) continue;
            ComPtr<IPropertyStore> props;
            if (FAILED(dev->OpenPropertyStore(STGM_READ, &props))) continue;
            PROPVARIANT v;
            PropVariantInit(&v);
            juce::String friendly;
            if (SUCCEEDED(props->GetValue(kFriendly, &v)) && v.vt == VT_LPWSTR) friendly = juce::String(v.pwszVal);
            PropVariantClear(&v);
            if (friendly != deviceName) continue;

            ComPtr<IAudioSessionManager2> mgr;
            if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**) &mgr))) {
                found.add("error: cannot read sessions");
                continue;
            }
            ComPtr<IAudioSessionEnumerator> sessions;
            int n = 0;
            if (FAILED(mgr->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&n))) continue;
            for (int k = 0; k < n; ++k) {
                ComPtr<IAudioSessionControl> c;
                if (FAILED(sessions->GetSession(k, &c))) continue;
                AudioSessionState st = AudioSessionStateInactive;
                c->GetState(&st);
                if (st != AudioSessionStateActive) continue;
                ComPtr<IAudioSessionControl2> c2;
                DWORD pid = 0;
                if (SUCCEEDED(c->QueryInterface(__uuidof(IAudioSessionControl2), (void**) &c2))) c2->GetProcessId(&pid);
                if (pid == GetCurrentProcessId()) continue;
                found.add(juce::String((int) pid) + " " + processName(pid));
            }
        }
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return found;
}

int endpointFormFactor(const juce::String& deviceName)
{
    int result = -1;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        static const PROPERTYKEY kFriendly = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
        static const PROPERTYKEY kFormFactor = { { 0x1da5d803, 0xd492, 0x4edd, { 0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e } }, 0 };
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDeviceCollection> col;
        UINT count = 0;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**) &en))
            && SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)))
            col->GetCount(&count);
        for (UINT i = 0; i < count && result < 0; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(col->Item(i, &dev))) continue;
            ComPtr<IPropertyStore> props;
            if (FAILED(dev->OpenPropertyStore(STGM_READ, &props))) continue;
            PROPVARIANT v;
            PropVariantInit(&v);
            juce::String friendly;
            if (SUCCEEDED(props->GetValue(kFriendly, &v)) && v.vt == VT_LPWSTR) friendly = juce::String(v.pwszVal);
            PropVariantClear(&v);
            if (friendly != deviceName) continue;
            PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(kFormFactor, &v)) && v.vt == VT_UI4) result = (int) v.ulVal;
            PropVariantClear(&v);
            if (result < 0) result = 10;
        }
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return result;
}

int userDuckingPreference()
{
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Multimedia\\Audio", L"UserDuckingPreference", RRF_RT_REG_DWORD, nullptr, &v,
                     &size) != ERROR_SUCCESS)
        return 1;   // not set: Windows reduces other sounds by 80 %
    return (int) v;
}

static juce::String friendlyName(IMMDevice* dev)
{
    static const PROPERTYKEY kFriendly = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
    juce::String friendly;
    ComPtr<IPropertyStore> props;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &props))) return friendly;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(props->GetValue(kFriendly, &v)) && v.vt == VT_LPWSTR) friendly = juce::String(v.pwszVal);
    PropVariantClear(&v);
    return friendly;
}

int excludeOwnSessionsFromDucking(const juce::StringArray& names, juce::String& log)
{
    int done = 0;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDeviceCollection> col;
        UINT count = 0;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**) &en))
            && SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)))
            col->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(col->Item(i, &dev))) continue;
            const auto name = friendlyName(dev.p);
            if (name.isEmpty() || !names.contains(name)) continue;
            ComPtr<IAudioSessionManager2> mgr;
            ComPtr<IAudioSessionEnumerator> sessions;
            int n = 0;
            if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**) &mgr)) || FAILED(mgr->GetSessionEnumerator(&sessions))
                || FAILED(sessions->GetCount(&n))) {
                log << name << ": cannot read sessions\n";
                continue;
            }
            int mine = 0, ok = 0;
            for (int k = 0; k < n; ++k) {
                ComPtr<IAudioSessionControl> c;
                ComPtr<IAudioSessionControl2> c2;
                DWORD pid = 0;
                if (FAILED(sessions->GetSession(k, &c)) || FAILED(c->QueryInterface(__uuidof(IAudioSessionControl2), (void**) &c2))) continue;
                if (FAILED(c2->GetProcessId(&pid)) || pid != GetCurrentProcessId()) continue;   // ours only
                ++mine;
                if (SUCCEEDED(c2->SetDuckingPreference(TRUE))) ++ok;
            }
            log << name << ": own sessions " << mine << ", ducking opt-out " << ok << "\n";
            done += ok;
        }
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return done;
}

juce::StringArray communicationSessions()
{
    juce::StringArray found;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        ComPtr<IMMDeviceEnumerator> en;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**) &en))) {
            for (auto flow : { eRender, eCapture }) {
                ComPtr<IMMDevice> dev;
                if (FAILED(en->GetDefaultAudioEndpoint(flow, eCommunications, &dev))) continue;
                const auto devName = friendlyName(dev.p);
                ComPtr<IAudioSessionManager2> mgr;
                ComPtr<IAudioSessionEnumerator> sessions;
                int n = 0;
                if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**) &mgr)) || FAILED(mgr->GetSessionEnumerator(&sessions))
                    || FAILED(sessions->GetCount(&n)))
                    continue;
                for (int k = 0; k < n; ++k) {
                    ComPtr<IAudioSessionControl> c;
                    ComPtr<IAudioSessionControl2> c2;
                    DWORD pid = 0;
                    AudioSessionState st = AudioSessionStateInactive;
                    if (FAILED(sessions->GetSession(k, &c)) || FAILED(c->GetState(&st)) || st != AudioSessionStateActive) continue;
                    if (FAILED(c->QueryInterface(__uuidof(IAudioSessionControl2), (void**) &c2)) || FAILED(c2->GetProcessId(&pid)) || pid == 0) continue;
                    found.add(juce::String(flow == eRender ? "play " : "rec ") + devName + ": " + juce::String((int) pid) + " " + processName(pid));
                }
            }
        }
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return found;
}

void sendHotkeyMessage(void* hwnd, int id)
{
    if (hwnd != nullptr) SendMessageW((HWND) hwnd, WM_HOTKEY, (WPARAM) id, 0);
}

bool trayIconRegistered(void* hwnd)
{
    if (hwnd == nullptr) return false;
    NOTIFYICONIDENTIFIER id {};
    id.cbSize = sizeof(id);
    id.hWnd = (HWND) hwnd;
    id.uID = (UINT) (UINT_PTR) hwnd;
    RECT r {};
    return SUCCEEDED(Shell_NotifyIconGetRect(&id, &r));
}

}  // namespace sm::win
