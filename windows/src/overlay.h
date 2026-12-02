// One monitor's overlay: click-through topmost window + DirectComposition swap chain + capture + renderer.
#pragma once
#include "renderer.h"
#include "capture.h"
#include <dcomp.h>
#include <dxgi1_2.h>

struct GpuDevice {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    LUID luid{};
};

class Overlay {
public:
    ~Overlay();
    bool create(GpuDevice* gpu, IDXGIOutput1* output, const RECT& rect, float dpiScale);
    void applySettings(const Settings& s);
    void show();
    void hide();
    // Called from the main loop. Returns false once a hide has finished.
    bool tick(double now);
    bool isHidden() const { return phase == Phase::Hidden; }
    bool failed() const { return captureFailed; }

private:
    enum class Phase { Hidden, Visible, Hiding };
    GpuDevice* gpu = nullptr;
    HWND hwnd = nullptr;
    RECT rect{};
    int W = 0, H = 0;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    std::unique_ptr<RainRenderer> renderer;
    DesktopCapture cap;
    ComPtr<IDXGIOutput1> output;

    Phase phase = Phase::Hidden;
    float fade = 0;
    double lastDraw = 0, lastTime = 0, lastTopmost = 0, shownAt = 0;
    uint64_t lastDrawnFrame = ~0ull;
    double animInterval = 1.0 / 30;
    bool captureFailed = false;
    void present();
};
