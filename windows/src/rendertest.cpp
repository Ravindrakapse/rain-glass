// Offline renderer for testing without a desktop (works with the WARP software rasterizer, e.g. in CI):
//   RainGlass.exe --render-test in.png out.png [--seconds 12] [--intensity 1] [--fog 2] [--scale 2] [--warp]
#include "renderer.h"
#include <wincodec.h>
#include <cstdio>
#include <string>
#include <vector>

static void Say(const char* fmt, const char* a = "", double b = 0, double c = 0) {
    char buf[512];
    snprintf(buf, sizeof buf, fmt, a, b, c);
    Log("%s", buf);
    if (AttachConsole(ATTACH_PARENT_PROCESS) || GetConsoleWindow()) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        printf("%s\n", buf);
        fflush(stdout);
    }
}

static bool LoadPNG(IWICImagingFactory* wic, const wchar_t* path, std::vector<uint8_t>& px, UINT& w, UINT& h) {
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    dec->GetFrame(0, &frame);
    ComPtr<IWICFormatConverter> conv;
    wic->CreateFormatConverter(&conv);
    conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    conv->GetSize(&w, &h);
    px.resize(size_t(w) * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, UINT(px.size()), px.data()));
}

static bool SavePNG(IWICImagingFactory* wic, const wchar_t* path, const uint8_t* px, UINT w, UINT h, UINT stride) {
    ComPtr<IWICStream> stream;
    wic->CreateStream(&stream);
    if (FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> frame;
    enc->CreateNewFrame(&frame, nullptr);
    frame->Initialize(nullptr);
    frame->SetSize(w, h);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    frame->WritePixels(h, stride, stride * h, const_cast<BYTE*>(px));
    frame->Commit();
    return SUCCEEDED(enc->Commit());
}

int RunRenderTest(int argc, wchar_t** argv) {
    if (argc < 2) { Say("usage: --render-test in.png out.png [--seconds N] [--warp]"); return 2; }
    std::wstring in = argv[0], out = argv[1];
    float seconds = 12, pxPerPt = 1.5f;
    int intensity = 1, fog = 2;
    bool warp = false;
    for (int i = 2; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::wstring(argv[++i]) : std::wstring(L"0"); };
        if (a == L"--seconds") seconds = std::stof(next());
        else if (a == L"--intensity") intensity = std::stoi(next());
        else if (a == L"--fog") fog = std::stoi(next());
        else if (a == L"--scale") pxPerPt = std::stof(next());
        else if (a == L"--warp") warp = true;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) { Say("WIC unavailable"); return 1; }
    std::vector<uint8_t> px;
    UINT W = 0, H = 0;
    if (!LoadPNG(wic.Get(), in.c_str(), px, W, H)) { Say("could not read input image"); return 1; }

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { Say("D3D11CreateDevice failed"); return 1; }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {px.data(), W * 4, 0};
    ComPtr<ID3D11Texture2D> screenTex;
    dev->CreateTexture2D(&td, &init, &screenTex);
    ComPtr<ID3D11ShaderResourceView> screenSRV;
    dev->CreateShaderResourceView(screenTex.Get(), nullptr, &screenSRV);

    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target;
    dev->CreateTexture2D(&td, nullptr, &target);
    ComPtr<ID3D11RenderTargetView> rtv;
    dev->CreateRenderTargetView(target.Get(), nullptr, &rtv);

    RainRenderer r(W / pxPerPt, H / pxPerPt, RainParams::preset(intensity));
    if (!r.init(dev.Get(), ctx.Get())) { Say("renderer init failed (see log)"); return 1; }
    r.look = LookParams::forFog(fog);
    r.resetWater(true);

    DWORD t0 = GetTickCount();
    int frames = int(seconds * 60);
    for (int f = 0; f < frames; f++) {
        r.render(rtv.Get(), W, H, screenSRV.Get(), W, H, 1, 1.0f / 60, 1.0f);
        if (f % 30 == 0) ctx->Flush();
    }

    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    dev->CreateTexture2D(&td, nullptr, &staging);
    ctx->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) { Say("readback failed"); return 1; }
    bool ok = SavePNG(wic.Get(), out.c_str(), (const uint8_t*)m.pData, W, H, m.RowPitch);
    ctx->Unmap(staging.Get(), 0);
    char info[64];
    snprintf(info, sizeof info, "%ux%u", W, H);
    Say("rendered %s: %.0f frames in %.2fs", info, double(frames), (GetTickCount() - t0) / 1000.0);
    return ok ? 0 : 1;
}
