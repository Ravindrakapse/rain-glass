#include "renderer.h"
#include "shaders.h"
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>
#include <algorithm>

bool CompileShader(const char* src, const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
    static pD3DCompile compile = [] {
        HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
        return m ? (pD3DCompile)GetProcAddress(m, "D3DCompile") : nullptr;
    }();
    if (!compile) { Log("d3dcompiler_47.dll not found"); return false; }
    ComPtr<ID3DBlob> err;
    HRESULT hr = compile(src, strlen(src), "rain.hlsl", nullptr, nullptr, entry, target,
                         D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
    if (FAILED(hr)) {
        Log("shader %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    return true;
}

bool RenderTarget2D::create(ID3D11Device* d, int width, int height, DXGI_FORMAT fmt) {
    if (tex && w == width && h == height) return true;
    tex.Reset(); rtv.Reset(); srv.Reset();
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1; td.Format = fmt;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(d->CreateTexture2D(&td, nullptr, &tex))) return false;
    d->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
    d->CreateShaderResourceView(tex.Get(), nullptr, &srv);
    w = width; h = height;
    return true;
}

struct WaterCB { float w, h, fieldK, pad; };
struct BlurCB { float tx, ty, dx, dy, sigma, p0, p1, p2; };
struct CompCB { float sizes[4], fog[4], drop[4], shade[4], trail[4], misc[4], extra[4]; };

static ComPtr<ID3D11Buffer> MakeCB(ID3D11Device* d, UINT size) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = (size + 15) & ~15u;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> b;
    d->CreateBuffer(&bd, nullptr, &b);
    return b;
}

static void UpdateCB(ID3D11DeviceContext* c, ID3D11Buffer* b, const void* data, size_t size) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(c->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, data, size); c->Unmap(b, 0); }
}

static ComPtr<ID3D11BlendState> MakeBlend(ID3D11Device* d, bool enable, D3D11_BLEND src, D3D11_BLEND dst, D3D11_BLEND_OP op,
                                          D3D11_BLEND srcA, D3D11_BLEND dstA) {
    D3D11_BLEND_DESC bd = {};
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = enable;
    rt.SrcBlend = src; rt.DestBlend = dst; rt.BlendOp = op;
    rt.SrcBlendAlpha = srcA; rt.DestBlendAlpha = dstA; rt.BlendOpAlpha = op;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D11BlendState> s;
    d->CreateBlendState(&bd, &s);
    return s;
}

bool RainRenderer::init(ID3D11Device* d, ID3D11DeviceContext* c) {
    dev = d; ctx = c;
    ComPtr<ID3DBlob> b;
#define VS(name, var) if (!CompileShader(kRainHLSL, name, "vs_5_0", b) || FAILED(dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &var))) return false;
#define PS(name, var) if (!CompileShader(kRainHLSL, name, "ps_5_0", b) || FAILED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &var))) return false;
    VS("dropVS", dropVS) VS("segVS", segVS) VS("fsVS", fsVS)
    PS("dropPS", dropPS) PS("segPS", segPS) PS("decayPS", decayPS) PS("copyPS", copyPS) PS("blurPS", blurPS) PS("compositePS", compositePS)
#undef VS
#undef PS
    bsAdd = MakeBlend(dev.Get(), true, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ONE);
    bsMax = MakeBlend(dev.Get(), true, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, D3D11_BLEND_ONE, D3D11_BLEND_ONE);
    bsErase = MakeBlend(dev.Get(), true, D3D11_BLEND_ZERO, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_INV_SRC_ALPHA);
    bsDecay = MakeBlend(dev.Get(), true, D3D11_BLEND_ZERO, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_BLEND_FACTOR);
    bsNone = MakeBlend(dev.Get(), false, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO);

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    dev->CreateRasterizerState(&rd, &rs);
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &linear);
    cbWater = MakeCB(dev.Get(), sizeof(WaterCB));
    cbBlur = MakeCB(dev.Get(), sizeof(BlurCB));
    cbComp = MakeCB(dev.Get(), sizeof(CompCB));
    return dropVS && compositePS && bsDecay && linear && cbComp;
}

void RainRenderer::resetWater(bool prewarm) {
    waterNeedsClear = true;
    lastBlurFrame = ~0ull;
    sim.reset(prewarm);
}

template <class T>
ID3D11ShaderResourceView* RainRenderer::upload(DynBuf& b, const std::vector<T>& data) {
    if (data.empty()) return nullptr;
    if (b.cap < data.size()) {
        UINT cap = UINT(data.size() * 3 / 2 + 64);
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = cap * sizeof(T);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = sizeof(T);
        b.buf.Reset(); b.srv.Reset();
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &b.buf))) return nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
        vd.Format = DXGI_FORMAT_UNKNOWN;
        vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        vd.Buffer.NumElements = cap;
        dev->CreateShaderResourceView(b.buf.Get(), &vd, &b.srv);
        b.cap = cap;
    }
    UpdateCB(ctx.Get(), b.buf.Get(), data.data(), data.size() * sizeof(T));
    return b.srv.Get();
}

void RainRenderer::setViewport(int w, int h) {
    D3D11_VIEWPORT vp = {0, 0, float(w), float(h), 0, 1};
    ctx->RSSetViewports(1, &vp);
}

void RainRenderer::drawFullscreen() {
    ctx->VSSetShader(fsVS.Get(), nullptr, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->Draw(3, 0);
}

void RainRenderer::render(ID3D11RenderTargetView* target, int W, int H, ID3D11ShaderResourceView* screen,
                          int sw, int sh, uint64_t screenFrameID, float dt, float fade) {
    const float zero[4] = {0, 0, 0, 0};
    dropT.create(dev.Get(), W, H, DXGI_FORMAT_R16G16_FLOAT);
    if (mistT.w != W || mistT.h != H) waterNeedsClear = true;
    mistT.create(dev.Get(), W, H, DXGI_FORMAT_R16G16_FLOAT);
    wetT.create(dev.Get(), W, H, DXGI_FORMAT_R16G16_FLOAT);

    time += dt;
    float scale = float(W) / sim.width;
    sim.step(dt * 60, scale);

    ctx->IASetInputLayout(nullptr);
    ctx->RSSetState(rs.Get());
    ID3D11ShaderResourceView* nullSRV[5] = {};
    ctx->PSSetShaderResources(0, 5, nullSRV);

    WaterCB wcb{float(W), float(H), look.fieldK, 0};
    UpdateCB(ctx.Get(), cbWater.Get(), &wcb, sizeof wcb);
    ctx->VSSetConstantBuffers(0, 1, cbWater.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, cbWater.GetAddressOf());
    setViewport(W, H);
    if (waterNeedsClear) {
        ctx->ClearRenderTargetView(mistT.rtv.Get(), zero);
        ctx->ClearRenderTargetView(wetT.rtv.Get(), zero);
        waterNeedsClear = false;
    }

    auto drawInstances = [&](ID3D11VertexShader* vs, ID3D11PixelShader* ps, UINT slot, ID3D11ShaderResourceView* srv, size_t count) {
        if (!srv || !count) return;
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->VSSetShaderResources(slot, 1, &srv);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->DrawInstanced(4, UINT(count), 0, 0);
        ID3D11ShaderResourceView* none = nullptr;
        ctx->VSSetShaderResources(slot, 1, &none);
    };
    auto decay = [&](float k) {
        float f[4] = {k, k, k, k};
        ctx->OMSetBlendState(bsDecay.Get(), f, 0xffffffff);
        ctx->PSSetShader(decayPS.Get(), nullptr, 0);
        drawFullscreen();
    };

    // condensation: dry a little, wipe where drops ran, add new specks
    ctx->OMSetRenderTargets(1, mistT.rtv.GetAddressOf(), nullptr);
    decay(std::exp(-dt / std::max(sim.params.mistLife, 1.0f)));
    ctx->OMSetBlendState(bsErase.Get(), nullptr, 0xffffffff);
    drawInstances(segVS.Get(), segPS.Get(), 1, upload(eraseBuf, sim.eraseSegs), sim.eraseSegs.size());
    ctx->OMSetBlendState(bsMax.Get(), nullptr, 0xffffffff);
    drawInstances(dropVS.Get(), dropPS.Get(), 0, upload(mistBuf, sim.mistInst), sim.mistInst.size());

    // wet streaks
    ctx->OMSetRenderTargets(1, wetT.rtv.GetAddressOf(), nullptr);
    decay(std::exp(-dt / std::max(look.wetLife, 0.5f)));
    ctx->OMSetBlendState(bsMax.Get(), nullptr, 0xffffffff);
    drawInstances(segVS.Get(), segPS.Get(), 1, upload(wetBuf, sim.wetSegs), sim.wetSegs.size());

    // drops (metaballs), rebuilt every frame
    ctx->ClearRenderTargetView(dropT.rtv.Get(), zero);
    ctx->OMSetRenderTargets(1, dropT.rtv.GetAddressOf(), nullptr);
    ctx->OMSetBlendState(bsAdd.Get(), nullptr, 0xffffffff);
    drawInstances(dropVS.Get(), dropPS.Get(), 0, upload(dropBuf, sim.dropInst), sim.dropInst.size());

    // out-of-focus copy of the screen at quarter resolution (only when the screen changed)
    ID3D11ShaderResourceView* soft = screen;
    if (look.blurPx > 0.5f) {
        int hw = std::max(sw / 2, 1), hh = std::max(sh / 2, 1), qw = std::max(sw / 4, 1), qh = std::max(sh / 4, 1);
        halfT.create(dev.Get(), hw, hh, DXGI_FORMAT_B8G8R8A8_UNORM);
        quarterT.create(dev.Get(), qw, qh, DXGI_FORMAT_B8G8R8A8_UNORM);
        blurA.create(dev.Get(), qw, qh, DXGI_FORMAT_B8G8R8A8_UNORM);
        blurB.create(dev.Get(), qw, qh, DXGI_FORMAT_B8G8R8A8_UNORM);
        if (screenFrameID != lastBlurFrame || look.blurPx != lastBlurPx) {
            ctx->OMSetBlendState(bsNone.Get(), nullptr, 0xffffffff);
            ctx->PSSetSamplers(0, 1, linear.GetAddressOf());
            auto pass = [&](RenderTarget2D& dst, ID3D11ShaderResourceView* src, ID3D11PixelShader* ps) {
                ctx->OMSetRenderTargets(1, dst.rtv.GetAddressOf(), nullptr);
                setViewport(dst.w, dst.h);
                ctx->PSSetShader(ps, nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &src);
                drawFullscreen();
                ID3D11ShaderResourceView* none = nullptr;
                ctx->PSSetShaderResources(0, 1, &none);
            };
            pass(halfT, screen, copyPS.Get());
            pass(quarterT, halfT.srv.Get(), copyPS.Get());
            ctx->PSSetConstantBuffers(0, 1, cbBlur.GetAddressOf());
            float sigma = std::max(look.blurPx / 4, 0.5f);
            BlurCB bh{1.0f / qw, 1.0f / qh, 1, 0, sigma, 0, 0, 0};
            UpdateCB(ctx.Get(), cbBlur.Get(), &bh, sizeof bh);
            pass(blurA, quarterT.srv.Get(), blurPS.Get());
            BlurCB bv{1.0f / qw, 1.0f / qh, 0, 1, sigma, 0, 0, 0};
            UpdateCB(ctx.Get(), cbBlur.Get(), &bv, sizeof bv);
            pass(blurB, blurA.srv.Get(), blurPS.Get());
            lastBlurFrame = screenFrameID;
            lastBlurPx = look.blurPx;
        }
        soft = blurB.srv.Get();
    }

    // composite
    const LookParams& l = look;
    CompCB cb = {
        {1.0f / W, 1.0f / H, float(W), float(H)},
        {l.fogR, l.fogG, l.fogB, l.fog},
        {l.threshold, l.slope, l.refrBase * scale, l.refrK},
        {l.bodyGain, l.rimWidth, l.spec, l.specPow},
        {l.trailLo, l.trailHi, l.trailDark, l.trailEdge},
        {fade, time, soft == screen ? 0.0f : l.blurMix, l.glow},
        {l.glowWhite, l.contactDark, 0, 0},
    };
    UpdateCB(ctx.Get(), cbComp.Get(), &cb, sizeof cb);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->OMSetBlendState(bsNone.Get(), nullptr, 0xffffffff);
    setViewport(W, H);
    ctx->PSSetConstantBuffers(0, 1, cbComp.GetAddressOf());
    ctx->PSSetSamplers(0, 1, linear.GetAddressOf());
    ID3D11ShaderResourceView* srvs[5] = {screen, soft, dropT.srv.Get(), mistT.srv.Get(), wetT.srv.Get()};
    ctx->PSSetShaderResources(0, 5, srvs);
    ctx->PSSetShader(compositePS.Get(), nullptr, 0);
    drawFullscreen();
    ctx->PSSetShaderResources(0, 5, nullSRV);
}
