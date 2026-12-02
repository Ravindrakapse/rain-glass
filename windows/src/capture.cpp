#include "capture.h"
#include <cstdio>

bool DesktopCapture::init(ID3D11Device* d, IDXGIOutput1* o) {
    dev = d;
    output = o;
    return duplicate();
}

bool DesktopCapture::duplicate() {
    dup.Reset();
    HRESULT hr = output->DuplicateOutput(dev.Get(), &dup);
    if (FAILED(hr)) {
        char buf[64];
        snprintf(buf, sizeof buf, "DuplicateOutput failed 0x%08lx", (unsigned long)hr);
        lastError = buf;
        Log("%s", buf);
        retryAt = GetTickCount() + 1000;
        return false;
    }
    DXGI_OUTDUPL_DESC dd;
    dup->GetDesc(&dd);
    if (dd.Rotation != DXGI_MODE_ROTATION_IDENTITY && dd.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
        Log("note: rotated display (%d) is shown unrotated", (int)dd.Rotation);
    if ((int)dd.ModeDesc.Width != width || (int)dd.ModeDesc.Height != height || !copy) {
        width = dd.ModeDesc.Width;
        height = dd.ModeDesc.Height;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        copy.Reset(); srv.Reset();
        dev->CreateTexture2D(&td, nullptr, &copy);
        dev->CreateShaderResourceView(copy.Get(), nullptr, &srv);
        hasFrame = false;
    }
    Log("desktop duplication ready %dx%d", width, height);
    return true;
}

bool DesktopCapture::poll(ID3D11DeviceContext* ctx) {
    if (!dup) {
        if (GetTickCount() < retryAt) return false;
        if (!duplicate()) return false;
    }
    DXGI_OUTDUPL_FRAME_INFO info;
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup->AcquireNextFrame(0, &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        Log("duplication lost (0x%08lx), recreating", (unsigned long)hr);
        dup.Reset();
        retryAt = GetTickCount() + 200;
        return false;
    }
    if (FAILED(hr)) { retryAt = GetTickCount() + 500; dup.Reset(); return false; }

    bool updated = false;
    if (info.LastPresentTime.QuadPart != 0 || !hasFrame) {  // only the pointer moved otherwise
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(res.As(&tex))) {
            D3D11_TEXTURE2D_DESC td;
            tex->GetDesc(&td);
            if ((int)td.Width == width && (int)td.Height == height && td.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                ctx->CopyResource(copy.Get(), tex.Get());
                hasFrame = true;
                frameID++;
                updated = true;
            } else if (td.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
                Log("unexpected desktop format %d", (int)td.Format);
            }
        }
    }
    dup->ReleaseFrame();
    return updated;
}

void DesktopCapture::release() {
    dup.Reset();
    srv.Reset();
    copy.Reset();
    hasFrame = false;
}
