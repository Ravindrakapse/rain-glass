// Direct3D 11 renderer: water height fields + fogged-glass composite (port of Renderer.swift).
#pragma once
#include "common.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <memory>

using Microsoft::WRL::ComPtr;

struct RenderTarget2D {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    int w = 0, h = 0;
    bool create(ID3D11Device* dev, int w, int h, DXGI_FORMAT fmt);
};

class RainRenderer {
public:
    RainRenderer(float pointsW, float pointsH, const RainParams& p) : sim(pointsW, pointsH, p) {}
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx);
    void resetWater(bool prewarm);
    // Advances the simulation by dt seconds and renders into `target` (W x H pixels).
    void render(ID3D11RenderTargetView* target, int W, int H, ID3D11ShaderResourceView* screen,
                int sw, int sh, uint64_t screenFrameID, float dt, float fade);

    RainSimulation sim;
    LookParams look;

private:
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> dropVS, segVS, fsVS;
    ComPtr<ID3D11PixelShader> dropPS, segPS, decayPS, copyPS, blurPS, compositePS;
    ComPtr<ID3D11BlendState> bsAdd, bsMax, bsErase, bsDecay, bsNone;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11SamplerState> linear;
    ComPtr<ID3D11Buffer> cbWater, cbBlur, cbComp;
    struct DynBuf { ComPtr<ID3D11Buffer> buf; ComPtr<ID3D11ShaderResourceView> srv; UINT cap = 0; };
    DynBuf dropBuf, mistBuf, wetBuf, eraseBuf;

    RenderTarget2D dropT, mistT, wetT, halfT, quarterT, blurA, blurB;
    bool waterNeedsClear = true;
    uint64_t lastBlurFrame = ~0ull;
    float lastBlurPx = -1;
    float time = 0;

    template <class T> ID3D11ShaderResourceView* upload(DynBuf& b, const std::vector<T>& data);
    void setViewport(int w, int h);
    void drawFullscreen();
};

// Runtime HLSL compile (d3dcompiler_47.dll, present on every Windows 10/11 install).
bool CompileShader(const char* src, const char* entry, const char* target, ComPtr<ID3DBlob>& out);
