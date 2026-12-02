#include "overlay.h"
#include <algorithm>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

typedef HRESULT(WINAPI* PFN_DCompCreate)(IDXGIDevice*, REFIID, void**);

static const wchar_t* kOverlayClass = L"RainGlassOverlay";

static void RegisterOverlayClass() {
    static bool done = false;
    if (done) return;
    WNDCLASSEXW wc = {sizeof wc};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kOverlayClass;
    RegisterClassExW(&wc);
    done = true;
}

Overlay::~Overlay() {
    cap.release();
    if (hwnd) DestroyWindow(hwnd);
}

bool Overlay::create(GpuDevice* g, IDXGIOutput1* out, const RECT& r, float dpiScale) {
    gpu = g;
    output = out;
    rect = r;
    W = r.right - r.left;
    H = r.bottom - r.top;
    RegisterOverlayClass();

    // Click-through (LAYERED|TRANSPARENT), always on top, no taskbar/Alt+Tab entry, never activated,
    // and no redirection bitmap because DirectComposition supplies the content.
    hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                               WS_EX_NOREDIRECTIONBITMAP,
                           kOverlayClass, L"Rain Glass", WS_POPUP, r.left, r.top, W, H, nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) { Log("CreateWindowEx failed %lu", GetLastError()); return false; }
    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    // Keep the glass out of every screen capture, including our own Desktop Duplication stream.
    if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
        Log("SetWindowDisplayAffinity failed %lu (needs Windows 10 2004 or newer)", GetLastError());
        return false;
    }

    // Swap chain for composition (premultiplied alpha lets us fade in and out).
    ComPtr<IDXGIDevice> dxgiDev;
    gpu->dev.As(&dxgiDev);
    ComPtr<IDXGIFactory2> factory;
    gpu->adapter->GetParent(IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W; sd.Height = H;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    sd.Scaling = DXGI_SCALING_STRETCH;
    HRESULT hr = factory->CreateSwapChainForComposition(gpu->dev.Get(), &sd, nullptr, &swap);
    if (FAILED(hr)) { Log("CreateSwapChainForComposition failed 0x%08lx", (unsigned long)hr); return false; }
    ComPtr<ID3D11Texture2D> back;
    swap->GetBuffer(0, IID_PPV_ARGS(&back));
    gpu->dev->CreateRenderTargetView(back.Get(), nullptr, &rtv);

    static PFN_DCompCreate dcompCreate = [] {
        HMODULE m = LoadLibraryW(L"dcomp.dll");
        return m ? (PFN_DCompCreate)GetProcAddress(m, "DCompositionCreateDevice") : nullptr;
    }();
    if (!dcompCreate || FAILED(dcompCreate(dxgiDev.Get(), __uuidof(IDCompositionDevice), (void**)dcomp.GetAddressOf()))) {
        Log("DCompositionCreateDevice failed");
        return false;
    }
    dcomp->CreateTargetForHwnd(hwnd, TRUE, &target);
    dcomp->CreateVisual(&visual);
    visual->SetContent(swap.Get());
    target->SetRoot(visual.Get());
    dcomp->Commit();

    renderer = std::make_unique<RainRenderer>(W / dpiScale, H / dpiScale, RainParams::preset(1));
    if (!renderer->init(gpu->dev.Get(), gpu->ctx.Get())) { Log("renderer init failed"); return false; }
    Log("overlay ready %dx%d at %ld,%ld (scale %.2f)", W, H, r.left, r.top, dpiScale);
    return true;
}

void Overlay::applySettings(const Settings& s) {
    RainParams p = RainParams::preset(s.intensity);
    LookParams l = LookParams::forFog(s.fog);
    auto t = LoadTuning();
    ApplyTuning(t, l, p);
    renderer->sim.params = p;
    renderer->look = l;
    double fps = s.smooth ? 60 : 30;
    if (t.count("fps")) fps = std::clamp((double)t["fps"], 15.0, 144.0);
    animInterval = 1.0 / fps;
}

void Overlay::show() {
    if (phase == Phase::Visible) return;
    if (phase == Phase::Hiding) { phase = Phase::Visible; return; }
    captureFailed = false;
    if (!cap.init(gpu->dev.Get(), output.Get())) { captureFailed = true; return; }
    renderer->resetWater(true);
    fade = 0;
    lastTime = lastDraw = 0;
    lastDrawnFrame = ~0ull;
    // start fully transparent until the first desktop image arrives
    const float zero[4] = {0, 0, 0, 0};
    gpu->ctx->ClearRenderTargetView(rtv.Get(), zero);
    present();
    SetWindowPos(hwnd, HWND_TOPMOST, rect.left, rect.top, W, H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    phase = Phase::Visible;
}

void Overlay::hide() {
    if (phase == Phase::Visible) phase = Phase::Hiding;
}

void Overlay::present() {
    swap->Present(0, 0);
}

bool Overlay::tick(double now) {
    if (phase == Phase::Hidden) return false;
    bool newFrame = cap.poll(gpu->ctx.Get());
    if (!cap.hasFrame) return true;

    if (now - lastTopmost > 1.0) {  // the taskbar likes to put itself back on top
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        lastTopmost = now;
    }
    bool animating = phase == Phase::Hiding || fade < 1;
    if (!(animating || newFrame || cap.frameID != lastDrawnFrame || now - lastDraw >= animInterval - 0.004)) return true;

    float dt = lastTime > 0 ? float(std::min(std::max(now - lastTime, 0.0), 0.05)) : 1.0f / 60;
    lastTime = now;
    lastDraw = now;
    lastDrawnFrame = cap.frameID;
    if (phase == Phase::Visible) fade = std::min(1.0f, fade + dt / 0.9f);
    else fade = std::max(0.0f, fade - dt / 0.45f);
    float s = fade * fade * (3 - 2 * fade);

    renderer->render(rtv.Get(), W, H, cap.srv.Get(), cap.width, cap.height, cap.frameID, dt, s);
    present();

    if (phase == Phase::Hiding && fade <= 0) {
        ShowWindow(hwnd, SW_HIDE);
        cap.release();
        phase = Phase::Hidden;
        return false;
    }
    return true;
}
