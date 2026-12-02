// Rain Glass for Windows: tray app + global hotkey that turns every display into a rainy window.
#include "overlay.h"
#include "audio.h"
#include <shellapi.h>
#include <dxgi1_2.h>
#include <mmsystem.h>
#include <memory>
#include <vector>

int RunRenderTest(int argc, wchar_t** argv);  // rendertest.cpp

namespace {
const wchar_t* kMsgClass = L"RainGlassMessageWindow";
enum : UINT {
    WM_TRAY = WM_APP + 1,
    ID_TOGGLE = 100, ID_INT0 = 110, ID_FOG0 = 120, ID_SOUND = 130, ID_THUNDER = 131, ID_VOL0 = 140,
    ID_HK0 = 150, ID_PERF0 = 160, ID_ALL = 170, ID_LOGIN = 171, ID_LOG = 172, ID_QUIT = 199,
    TIMER_RESTART = 1,
};

HINSTANCE gInst;
HWND gWnd;
NOTIFYICONDATAW gTray{};
UINT gTaskbarCreated, gToggleMsg;
Settings gSettings;
RainAudio gAudio;
std::vector<std::unique_ptr<GpuDevice>> gGpus;
std::vector<std::unique_ptr<Overlay>> gOverlays, gClosing;
bool gActive = false, gHotkeyOk = false, gTimerRes = false;

double Now() {
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / double(freq.QuadPart);
}

float MonitorScale(HMONITOR mon) {
    typedef HRESULT(WINAPI * GetDpiForMonitorFn)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn fn = [] {
        HMODULE m = LoadLibraryW(L"shcore.dll");
        return m ? (GetDpiForMonitorFn)GetProcAddress(m, "GetDpiForMonitor") : nullptr;
    }();
    UINT dx = 96, dy = 96;
    if (fn) fn(mon, 0 /*MDT_EFFECTIVE_DPI*/, &dx, &dy);
    return dx / 96.0f;
}

GpuDevice* DeviceFor(IDXGIAdapter1* adapter) {
    DXGI_ADAPTER_DESC1 ad;
    adapter->GetDesc1(&ad);
    for (auto& g : gGpus)
        if (g->luid.LowPart == ad.AdapterLuid.LowPart && g->luid.HighPart == ad.AdapterLuid.HighPart) return g.get();
    auto g = std::make_unique<GpuDevice>();
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2,
                                   D3D11_SDK_VERSION, &g->dev, nullptr, &g->ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + 1, 1,
                               D3D11_SDK_VERSION, &g->dev, nullptr, &g->ctx);
    }
    if (FAILED(hr)) { Log("D3D11CreateDevice failed 0x%08lx", (unsigned long)hr); return nullptr; }
    g->adapter = adapter;
    g->luid = ad.AdapterLuid;
    char name[128];
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name, nullptr, nullptr);
    Log("GPU: %s", name);
    gGpus.push_back(std::move(g));
    return gGpus.back().get();
}

bool BuildOverlays() {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++, adapter.Reset()) {
        DXGI_ADAPTER_DESC1 ad;
        adapter->GetDesc1(&ad);
        if (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        ComPtr<IDXGIOutput> out;
        for (UINT j = 0; adapter->EnumOutputs(j, &out) != DXGI_ERROR_NOT_FOUND; j++, out.Reset()) {
            DXGI_OUTPUT_DESC od;
            out->GetDesc(&od);
            if (!od.AttachedToDesktop) continue;
            MONITORINFO mi = {sizeof mi};
            GetMonitorInfoW(od.Monitor, &mi);
            if (!gSettings.allDisplays && !(mi.dwFlags & MONITORINFOF_PRIMARY)) continue;
            ComPtr<IDXGIOutput1> out1;
            if (FAILED(out.As(&out1))) continue;
            GpuDevice* gpu = DeviceFor(adapter.Get());
            if (!gpu) continue;
            auto ov = std::make_unique<Overlay>();
            if (ov->create(gpu, out1.Get(), od.DesktopCoordinates, MonitorScale(od.Monitor))) gOverlays.push_back(std::move(ov));
        }
    }
    return !gOverlays.empty();
}

void UpdateTray() {
    wcscpy_s(gTray.szTip, gActive ? L"Rain Glass — raining" : L"Rain Glass");
    Shell_NotifyIconW(NIM_MODIFY, &gTray);
}

void ShowError(const wchar_t* text) {
    std::wstring msg = text;
    msg += L"\n\nDetails: " + AppDataPath(L"RainGlass.log");
    MessageBoxW(gWnd, msg.c_str(), L"Rain Glass", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}

void Deactivate(bool immediate = false) {
    if (!gActive) return;
    gActive = false;
    Log("deactivate");
    for (auto& o : gOverlays) { o->hide(); gClosing.push_back(std::move(o)); }
    gOverlays.clear();
    if (immediate) gClosing.clear();
    gAudio.stop(immediate);
    UpdateTray();
}

void Activate() {
    if (gActive) return;
    gClosing.clear();
    Log("activate");
    if (!BuildOverlays()) {
        ShowError(L"Rain Glass couldn't create its overlay. It needs Windows 10 (version 2004) or newer with a Direct3D 11 GPU.");
        gOverlays.clear();
        return;
    }
    for (auto& o : gOverlays) { o->applySettings(gSettings); o->show(); }
    for (auto& o : gOverlays) {
        if (o->failed()) {
            gOverlays.clear();
            ShowError(L"Rain Glass couldn't capture the screen (Desktop Duplication was refused). Close other screen "
                      L"capture tools and try again; on laptops with two GPUs, run Rain Glass on the GPU that drives the display.");
            return;
        }
    }
    gActive = true;
    if (gSettings.sound) gAudio.start(gSettings.intensity, gSettings.thunder, gSettings.volumeGain());
    UpdateTray();
}

void Toggle() { gActive ? Deactivate() : Activate(); }

void RegisterHotkey() {
    UnregisterHotKey(gWnd, 1);
    const HotKeyPreset& p = kHotKeys[gSettings.hotkey];
    gHotkeyOk = RegisterHotKey(gWnd, 1, p.mods | 0x4000 /*MOD_NOREPEAT*/, p.vk) != 0;
    Log("hotkey %ls registered=%d", p.title, (int)gHotkeyOk);
}

bool LoginEnabled() {
    wchar_t buf[MAX_PATH];
    DWORD size = sizeof buf;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"RainGlass",
                        RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS;
}

void SetLogin(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(path) + L"\"";
        RegSetValueExW(k, L"RainGlass", 0, REG_SZ, (const BYTE*)v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, L"RainGlass");
    }
    RegCloseKey(k);
}

void ApplySettingsChange() {
    gSettings.save();
    for (auto& o : gOverlays) o->applySettings(gSettings);
    if (gActive && gSettings.sound) gAudio.start(gSettings.intensity, gSettings.thunder, gSettings.volumeGain());
    else gAudio.stop();
}

void ShowMenu() {
    HMENU m = CreatePopupMenu();
    auto check = [](HMENU h, UINT id, const wchar_t* text, bool on) { AppendMenuW(h, MF_STRING | (on ? MF_CHECKED : 0), id, text); };
    std::wstring t = gActive ? L"Stop the Rain\t" : L"Let It Rain\t";
    t += kHotKeys[gSettings.hotkey].title;
    AppendMenuW(m, MF_STRING | MF_DEFAULT, ID_TOGGLE, t.c_str());
    if (!gHotkeyOk) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"Hotkey is used by another app — pick another");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    HMENU rain = CreatePopupMenu();
    const wchar_t* rainNames[] = {L"Drizzle", L"Rain", L"Downpour"};
    for (int i = 0; i < 3; i++) check(rain, ID_INT0 + i, rainNames[i], gSettings.intensity == i);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)rain, L"Rain");
    HMENU fog = CreatePopupMenu();
    const wchar_t* fogNames[] = {L"Clear", L"Light", L"Medium", L"Heavy"};
    for (int i = 0; i < 4; i++) check(fog, ID_FOG0 + i, fogNames[i], gSettings.fog == i);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)fog, L"Glass Fog");
    HMENU snd = CreatePopupMenu();
    check(snd, ID_SOUND, L"Rain Sound", gSettings.sound);
    check(snd, ID_THUNDER, L"Distant Thunder", gSettings.thunder);
    AppendMenuW(snd, MF_SEPARATOR, 0, nullptr);
    const wchar_t* volNames[] = {L"Volume: Quiet", L"Volume: Medium", L"Volume: Loud"};
    for (int i = 0; i < 3; i++) check(snd, ID_VOL0 + i, volNames[i], gSettings.volume == i);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)snd, L"Sound");
    HMENU perf = CreatePopupMenu();
    check(perf, ID_PERF0, L"Cool — 30 fps (less heat)", !gSettings.smooth);
    check(perf, ID_PERF0 + 1, L"Smooth — 60 fps", gSettings.smooth);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)perf, L"Performance");
    HMENU hk = CreatePopupMenu();
    for (int i = 0; i < 4; i++) check(hk, ID_HK0 + i, kHotKeys[i].title, gSettings.hotkey == i);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)hk, L"Hotkey");
    check(m, ID_ALL, L"Cover All Displays", gSettings.allDisplays);
    check(m, ID_LOGIN, L"Start with Windows", LoginEnabled());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_LOG, L"Open Log");
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quit Rain Glass");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(gWnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, gWnd, nullptr);
    PostMessageW(gWnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

void OnCommand(UINT id) {
    if (id == ID_TOGGLE) Toggle();
    else if (id >= ID_INT0 && id < ID_INT0 + 3) { gSettings.intensity = id - ID_INT0; ApplySettingsChange(); }
    else if (id >= ID_FOG0 && id < ID_FOG0 + 4) { gSettings.fog = id - ID_FOG0; ApplySettingsChange(); }
    else if (id == ID_SOUND) { gSettings.sound = !gSettings.sound; ApplySettingsChange(); }
    else if (id == ID_THUNDER) { gSettings.thunder = !gSettings.thunder; ApplySettingsChange(); }
    else if (id >= ID_VOL0 && id < ID_VOL0 + 3) { gSettings.volume = id - ID_VOL0; ApplySettingsChange(); }
    else if (id >= ID_PERF0 && id < ID_PERF0 + 2) { gSettings.smooth = id == ID_PERF0 + 1; ApplySettingsChange(); }
    else if (id >= ID_HK0 && id < ID_HK0 + 4) { gSettings.hotkey = id - ID_HK0; gSettings.save(); RegisterHotkey(); }
    else if (id == ID_ALL) {
        gSettings.allDisplays = !gSettings.allDisplays;
        gSettings.save();
        if (gActive) { Deactivate(true); SetTimer(gWnd, TIMER_RESTART, 400, nullptr); }
    } else if (id == ID_LOGIN) SetLogin(!LoginEnabled());
    else if (id == ID_LOG) ShellExecuteW(nullptr, L"open", AppDataPath(L"RainGlass.log").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    else if (id == ID_QUIT) { Deactivate(true); DestroyWindow(gWnd); }
}

void AddTrayIcon() {
    gTray.cbSize = sizeof gTray;
    gTray.hWnd = gWnd;
    gTray.uID = 1;
    gTray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    gTray.uCallbackMessage = WM_TRAY;
    gTray.hIcon = LoadIconW(gInst, MAKEINTRESOURCEW(1));
    if (!gTray.hIcon) gTray.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(gTray.szTip, L"Rain Glass");
    Shell_NotifyIconW(NIM_ADD, &gTray);
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == gTaskbarCreated) { AddTrayIcon(); return 0; }
    if (msg == gToggleMsg) { Toggle(); return 0; }
    switch (msg) {
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONDBLCLK) Toggle();
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP) ShowMenu();
        return 0;
    case WM_HOTKEY: Toggle(); return 0;
    case WM_COMMAND: OnCommand(LOWORD(wp)); return 0;
    case WM_DISPLAYCHANGE:
        Log("display change");
        if (gActive) { Deactivate(true); SetTimer(h, TIMER_RESTART, 800, nullptr); }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_RESTART) { KillTimer(h, TIMER_RESTART); Activate(); }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND) Deactivate(true);
        return TRUE;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &gTray);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++)
        if (wcscmp(argv[i], L"--render-test") == 0) return RunRenderTest(argc - i - 1, argv + i + 1);

    // Per-monitor DPI awareness so overlays cover every physical pixel.
    typedef BOOL(WINAPI * SetCtxFn)(HANDLE);
    if (auto fn = (SetCtxFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))
        fn((HANDLE)-4 /*DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2*/);

    gInst = inst;
    gToggleMsg = RegisterWindowMessageW(L"RainGlassToggle");
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\RainGlassSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {  // second launch toggles the running copy
        if (HWND other = FindWindowW(kMsgClass, nullptr)) PostMessageW(other, gToggleMsg, 0, 0);
        return 0;
    }
    gTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    gSettings.load();
    Log("launch");

    WNDCLASSEXW wc = {sizeof wc};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kMsgClass;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    gWnd = CreateWindowExW(WS_EX_TOOLWINDOW, kMsgClass, L"Rain Glass", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    AddTrayIcon();
    RegisterHotkey();
    for (int i = 1; i < argc; i++)
        if (wcscmp(argv[i], L"--start") == 0) PostMessageW(gWnd, gToggleMsg, 0, 0);

    MSG msg;
    for (;;) {
        bool busy = gActive || !gClosing.empty();
        if (busy && !gTimerRes) { timeBeginPeriod(1); gTimerRes = true; }
        if (!busy && gTimerRes) { timeEndPeriod(1); gTimerRes = false; }
        if (!busy) {
            if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, 4, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        bool quit = false;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { quit = true; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit) break;
        double now = Now();
        for (auto& o : gOverlays) o->tick(now);
        for (size_t i = 0; i < gClosing.size();) {
            if (!gClosing[i]->tick(now)) gClosing.erase(gClosing.begin() + i);
            else i++;
        }
    }
    gOverlays.clear();
    gClosing.clear();
    gAudio.stop(true);
    if (gTimerRes) timeEndPeriod(1);
    ReleaseMutex(mutex);
    return 0;
}
