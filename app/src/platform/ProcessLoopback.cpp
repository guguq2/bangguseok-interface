#include "platform/ProcessLoopback.h"

#include "core/Settings.h"

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>

#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "version.lib")

namespace sm::win {

template <typename T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// ------------------------------------------------------------------ process helpers
struct ProcInfo { DWORD parent = 0; juce::String exe; };

static std::map<DWORD, ProcInfo> processTable()
{
    std::map<DWORD, ProcInfo> t;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return t;
    PROCESSENTRY32W e {};
    e.dwSize = sizeof(e);
    if (Process32FirstW(snap, &e)) {
        do {
            t[e.th32ProcessID] = { e.th32ParentProcessID, juce::String(e.szExeFile) };
        } while (Process32NextW(snap, &e));
    }
    CloseHandle(snap);
    return t;
}

// walk up while the parent is the same program (chrome's audio runs in a child chrome.exe)
static DWORD topMost(DWORD pid, const std::map<DWORD, ProcInfo>& table)
{
    for (int guard = 0; guard < 16; ++guard) {
        auto it = table.find(pid);
        if (it == table.end()) break;
        auto parent = table.find(it->second.parent);
        if (parent == table.end() || parent->first == pid || !parent->second.exe.equalsIgnoreCase(it->second.exe)) break;
        pid = parent->first;
    }
    return pid;
}

static juce::String processPath(DWORD pid)
{
    juce::String path;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2] {};
        DWORD len = (DWORD) std::size(buf);
        if (QueryFullProcessImageNameW(h, 0, buf, &len)) path = juce::String(buf);
        CloseHandle(h);
    }
    return path;
}

static juce::String fileDescription(const juce::String& path)
{
    if (path.isEmpty()) return {};
    DWORD dummy = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.toWideCharPointer(), &dummy);
    if (size == 0) return {};
    juce::HeapBlock<char> data(size);
    if (!GetFileVersionInfoW(path.toWideCharPointer(), 0, size, data.get())) return {};
    struct Lang { WORD lang, cp; }* langs = nullptr;
    UINT langLen = 0;
    if (!VerQueryValueW(data.get(), L"\\VarFileInfo\\Translation", (void**) &langs, &langLen) || langLen < sizeof(Lang))
        return {};
    wchar_t key[64];
    swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", langs[0].lang, langs[0].cp);
    wchar_t* text = nullptr;
    UINT textLen = 0;
    if (VerQueryValueW(data.get(), key, (void**) &text, &textLen) && text != nullptr && textLen > 1)
        return juce::String(text).trim();
    return {};
}

bool isExcludedApp(const juce::String& exe)
{
    const auto e = exe.toLowerCase();
    return e.startsWith("discord") || e == "singmode.exe" || e == "singmodelooptest.exe";
}

std::vector<AudioApp> listAudioApps()
{
    std::vector<AudioApp> apps;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        const auto table = processTable();
        std::map<juce::String, AudioApp> byExe;
        Com<IMMDeviceEnumerator> en;
        Com<IMMDeviceCollection> col;
        UINT count = 0;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**) &en))
            && SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)))
            col->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            Com<IMMDevice> dev;
            Com<IAudioSessionManager2> mgr;
            Com<IAudioSessionEnumerator> sessions;
            int n = 0;
            if (FAILED(col->Item(i, &dev)) || FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**) &mgr))
                || FAILED(mgr->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&n)))
                continue;
            for (int k = 0; k < n; ++k) {
                Com<IAudioSessionControl> c;
                Com<IAudioSessionControl2> c2;
                if (FAILED(sessions->GetSession(k, &c)) || FAILED(c->QueryInterface(__uuidof(IAudioSessionControl2), (void**) &c2)))
                    continue;
                if (c2->IsSystemSoundsSession() == S_OK) continue;
                DWORD pid = 0;
                if (FAILED(c2->GetProcessId(&pid)) || pid == 0 || pid == GetCurrentProcessId()) continue;
                AudioSessionState state = AudioSessionStateInactive;
                c->GetState(&state);
                if (state == AudioSessionStateExpired) continue;
                auto it = table.find(pid);
                if (it == table.end()) continue;
                const auto exe = it->second.exe;
                if (isExcludedApp(exe)) continue;
                auto& a = byExe[exe.toLowerCase()];
                if (a.pid == 0) {
                    a.pid = topMost(pid, table);
                    a.exe = exe;
                }
                a.playing = a.playing || state == AudioSessionStateActive;
            }
        }
        for (auto& [key, a] : byExe) {
            a.name = fileDescription(processPath(a.pid));
            if (a.name.isEmpty() || a.name.length() > 40) a.name = a.exe.upToLastOccurrenceOf(".", false, false);
            apps.push_back(a);
        }
        std::sort(apps.begin(), apps.end(), [](const AudioApp& x, const AudioApp& y) {
            if (x.playing != y.playing) return x.playing;
            return x.name.compareIgnoreCase(y.name) < 0;
        });
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return apps;
}

juce::uint32 findAppPid(const juce::String& exe)
{
    if (exe.isEmpty()) return 0;
    for (const auto& a : listAudioApps())
        if (a.exe.equalsIgnoreCase(exe)) return a.pid;
    // running but with no audio session yet: capture its top-most process anyway
    const auto table = processTable();
    for (const auto& [pid, info] : table)
        if (info.exe.equalsIgnoreCase(exe) && pid != GetCurrentProcessId()) return (juce::uint32) topMost(pid, table);
    return 0;
}

// ------------------------------------------------------------------ activation handler
// ActivateAudioInterfaceAsync needs an agile completion handler.
class ActivationHandler : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    ActivationHandler() { done = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    virtual ~ActivationHandler() { CloseHandle(done); }

    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (out == nullptr) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (riid == __uuidof(IAgileObject))
            *out = static_cast<IAgileObject*>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG) ++refs; }
    STDMETHODIMP_(ULONG) Release() override
    {
        const auto r = --refs;
        if (r == 0) delete this;
        return (ULONG) r;
    }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override
    {
        HRESULT hr = E_FAIL;
        IUnknown* unk = nullptr;
        if (SUCCEEDED(op->GetActivateResult(&hr, &unk)) && SUCCEEDED(hr) && unk != nullptr)
            unk->QueryInterface(__uuidof(IAudioClient), (void**) &client);
        result = hr;
        if (unk) unk->Release();
        SetEvent(done);
        return S_OK;
    }

    HANDLE done = nullptr;
    IAudioClient* client = nullptr;   // owned by the caller after completion
    HRESULT result = E_PENDING;

private:
    std::atomic<long> refs { 1 };
};

// ------------------------------------------------------------------ capture
ProcessLoopback::ProcessLoopback() : juce::Thread("SingMode process capture")
{
    bufL.assign(48000, 0.0f);
    bufR.assign(48000, 0.0f);
}

ProcessLoopback::~ProcessLoopback() { stop(); }

void ProcessLoopback::start(juce::uint32 pid, Sink s)
{
    stop();
    targetPid = pid;
    sink = std::move(s);
    frames.store(0);
    glitches.store(0);
    packetCount.store(0);
    lastSound.store(juce::Time::getMillisecondCounterHiRes() * 0.001);
    {
        const juce::ScopedLock sl(errLock);
        err = {};
    }
    st.store((int) State::Starting);
    startThread(juce::Thread::Priority::highest);
}

void ProcessLoopback::stop()
{
    stopThread(2000);
    if (st.load() != (int) State::Failed && st.load() != (int) State::Ended) st.store((int) State::Off);
}

juce::String ProcessLoopback::error() const
{
    const juce::ScopedLock sl(errLock);
    return err;
}

double ProcessLoopback::secondsSinceSound() const
{
    return juce::Time::getMillisecondCounterHiRes() * 0.001 - lastSound.load();
}

void ProcessLoopback::fail(const juce::String& e)
{
    {
        const juce::ScopedLock sl(errLock);
        err = e;
    }
    st.store((int) State::Failed);
}

void ProcessLoopback::run()
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD) targetPid);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;

    auto cleanup = [&] {
        if (client) client->Stop();
        if (capture) capture->Release();
        if (client) client->Release();
        if (ready) CloseHandle(ready);
        if (proc) CloseHandle(proc);
        if (SUCCEEDED(init)) CoUninitialize();
    };

    if (proc == nullptr) {
        fail(K("프로그램이 꺼져 있습니다"));
        cleanup();
        return;
    }

    {   // ---- activate the process loop-back client
        AUDIOCLIENT_ACTIVATION_PARAMS params {};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId = (DWORD) targetPid;
        params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        PROPVARIANT pv {};
        pv.vt = VT_BLOB;
        pv.blob.cbSize = sizeof(params);
        pv.blob.pBlobData = (BYTE*) &params;

        auto* handler = new ActivationHandler();
        IActivateAudioInterfaceAsyncOperation* op = nullptr;
        HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, handler, &op);
        if (SUCCEEDED(hr)) {
            WaitForSingleObject(handler->done, 5000);
            hr = handler->result;
            client = handler->client;
            handler->client = nullptr;
        }
        if (op) op->Release();
        handler->Release();
        if (FAILED(hr) || client == nullptr) {
            fail(K("소리를 잡을 수 없습니다 (") + juce::String::toHexString((int) hr) + ")");
            cleanup();
            return;
        }
    }

    {   // ---- 48 kHz stereo float; 16-bit PCM as a fallback
        WAVEFORMATEX fmt {};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = sampleRate;
        fmt.wBitsPerSample = 32;
        fmt.nBlockAlign = (WORD) (fmt.nChannels * fmt.wBitsPerSample / 8);
        fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
        const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
        HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000 /* 20 ms */, 0, &fmt, nullptr);
        if (FAILED(hr)) {

            fail(K("소리 형식을 맞출 수 없습니다 (") + juce::String::toHexString((int) hr) + ")");
            cleanup();
            return;
        }
        if (FAILED(client->SetEventHandle(ready)) || FAILED(client->GetService(__uuidof(IAudioCaptureClient), (void**) &capture))
            || FAILED(client->Start())) {
            fail(K("소리 잡기를 시작할 수 없습니다"));
            cleanup();
            return;
        }
    }

    st.store((int) State::Running);
    while (!threadShouldExit()) {
        WaitForSingleObject(ready, 100);
        if (WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) {   // the program was closed
            {
                const juce::ScopedLock sl(errLock);
                err = K("프로그램이 꺼졌습니다");
            }
            st.store((int) State::Ended);
            break;
        }
        UINT32 next = 0;
        bool broken = false;
        while (SUCCEEDED(capture->GetNextPacketSize(&next)) && next > 0) {
            BYTE* data = nullptr;
            UINT32 n = 0;
            DWORD fl = 0;
            const HRESULT hr = capture->GetBuffer(&data, &n, &fl, nullptr, nullptr);
            if (FAILED(hr)) { broken = true; break; }
            if (fl & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) glitches.fetch_add(1);
            const int count = (int) juce::jmin<UINT32>(n, (UINT32) bufL.size());
            bool loud = false;
            if ((fl & AUDCLNT_BUFFERFLAGS_SILENT) || data == nullptr) {
                std::fill(bufL.begin(), bufL.begin() + count, 0.0f);
                std::fill(bufR.begin(), bufR.begin() + count, 0.0f);
            } else {
                const float* f = (const float*) data;
                for (int i = 0; i < count; ++i) {
                    bufL[(size_t) i] = f[2 * i];
                    bufR[(size_t) i] = f[2 * i + 1];
                    loud = loud || std::fabs(f[2 * i]) > 1.0e-4f || std::fabs(f[2 * i + 1]) > 1.0e-4f;
                }
            }
            capture->ReleaseBuffer(n);
            if (loud) lastSound.store(juce::Time::getMillisecondCounterHiRes() * 0.001);
            if (sink) sink(bufL.data(), bufR.data(), count);
            frames.fetch_add(count);
            packetCount.fetch_add(1);
        }
        if (broken) {
            fail(K("소리 잡기가 끊겼습니다"));
            break;
        }
    }
    cleanup();
}

}  // namespace sm::win
