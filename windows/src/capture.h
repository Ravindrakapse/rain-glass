// Desktop Duplication capture of one monitor. Our overlay windows use
// WDA_EXCLUDEFROMCAPTURE, so the captured image is what is *behind* the glass.
#pragma once
#include "common.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

class DesktopCapture {
public:
    bool init(ID3D11Device* dev, IDXGIOutput1* output);
    // Polls for a new desktop image; returns true when one was copied into `srv`.
    bool poll(ID3D11DeviceContext* ctx);
    void release();

    ComPtr<ID3D11ShaderResourceView> srv;
    int width = 0, height = 0;
    uint64_t frameID = 0;
    bool hasFrame = false;
    std::string lastError;

private:
    bool duplicate();
    ComPtr<ID3D11Device> dev;
    ComPtr<IDXGIOutput1> output;
    ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> copy;
    DWORD retryAt = 0;
};
