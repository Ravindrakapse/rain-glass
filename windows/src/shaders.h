// HLSL source, compiled at runtime with D3DCompile (port of macos/Sources/Shaders.swift).
#pragma once

static const char* kRainHLSL = R"HLSL(
// ------------------------------------------------------------------ shared
cbuffer WaterCB : register(b0) { float2 wSize; float fieldK; float wPad; };

struct DropInst { float4 a; float4 b; };   // a = (x, y, r, sx)  b = (sy, 0, 0, 0)   [pixels]
struct SegInst  { float4 ab; float4 wv; }; // ab = (ax, ay, bx, by)  wv = (width, strength, edge0, 0)
StructuredBuffer<DropInst> gDrops : register(t0);
StructuredBuffer<SegInst>  gSegs  : register(t1);

static const float2 kCorners[4] = { float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1) };

float4 toClip(float2 p) { return float4(p.x / wSize.x * 2.0 - 1.0, 1.0 - p.y / wSize.y * 2.0, 0.0, 1.0); }

// ------------------------------------------------------------------ drops (metaball height field)
struct DropOut { float4 pos : SV_Position; float2 local : TEXCOORD0; float r : TEXCOORD1; };

DropOut dropVS(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    DropInst d = gDrops[iid];
    float r = d.a.z;
    float2 shape = float2(d.a.w, d.b.x);
    float2 ext = shape * r * fieldK * float2(1.05, 1.35) + 1.5;
    float2 p = d.a.xy + kCorners[vid] * ext;
    DropOut o;
    o.pos = toClip(p);
    o.local = (p - d.a.xy) / (r * shape);
    o.r = r;
    return o;
}

float4 dropPS(DropOut i) : SV_Target {
    float2 q = i.local;
    float top = max(-q.y, 0.0);
    q.y *= (q.y < 0.0) ? 0.87 : 0.98;      // tear shape: pinched, longer top
    q.x *= 1.0 + top * 0.16;
    float dd = dot(q, q);
    float f = saturate(1.0 - dd / (fieldK * fieldK));   // metaball field, edge at dd == 1
    f *= f;
    float h = max(sqrt(max(1.3225 - dd, 0.0)) - 0.5679, 0.0);  // spherical cap height
    return float4(f, h * i.r, 0.0, 0.0);
}

// ------------------------------------------------------------------ capsules (wet streaks / wiping)
struct SegOut { float4 pos : SV_Position; float2 p : TEXCOORD0; float4 ab : TEXCOORD1; float3 ws : TEXCOORD2; };

SegOut segVS(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    SegInst s = gSegs[iid];
    float w = s.wv.x;
    float2 mn = min(s.ab.xy, s.ab.zw) - w - 1.5;
    float2 mx = max(s.ab.xy, s.ab.zw) + w + 1.5;
    float2 c = kCorners[vid] * 0.5 + 0.5;
    float2 p = lerp(mn, mx, c);
    SegOut o;
    o.pos = toClip(p);
    o.p = p;
    o.ab = s.ab;
    o.ws = s.wv.xyz;
    return o;
}

float4 segPS(SegOut i) : SV_Target {
    float2 a = i.ab.xy, b = i.ab.zw;
    float2 pa = i.p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-4));
    float d = length(pa - ba * h) / max(i.ws.x, 1e-3);
    float v = (1.0 - smoothstep(i.ws.z, 1.0, d)) * i.ws.y;
    return float4(v, v, v, v);
}

// ------------------------------------------------------------------ full-screen helpers
struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

FSOut fsVS(uint vid : SV_VertexID) {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    FSOut o;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 decayPS(FSOut i) : SV_Target { return float4(0, 0, 0, 0); }   // blend state does dst * factor

Texture2D gSrc : register(t0);
SamplerState gLinear : register(s0);
cbuffer BlurCB : register(b0) { float2 bTexel; float2 bDir; float bSigma; float3 bPad; };

float4 copyPS(FSOut i) : SV_Target { return gSrc.SampleLevel(gLinear, i.uv, 0); }

float4 blurPS(FSOut i) : SV_Target {
    int R = min((int)ceil(bSigma * 2.5), 24);
    float4 acc = 0; float wsum = 0;
    [loop] for (int k = -R; k <= R; k++) {
        float w = exp(-(k * k) / (2.0 * bSigma * bSigma));
        acc += gSrc.SampleLevel(gLinear, i.uv + bDir * bTexel * k, 0) * w;
        wsum += w;
    }
    return acc / wsum;
}

// ------------------------------------------------------------------ final composite
cbuffer CompCB : register(b0) {
    float4 cSizes;   // 1/W, 1/H, W, H
    float4 cFog;     // rgb, amount
    float4 cDrop;    // threshold, slope, refrBase(px), refrK
    float4 cShade;   // bodyGain, rimWidth, spec, specPow
    float4 cTrail;   // lo, hi, darken, edgeDarken
    float4 cMisc;    // fade, time, blurMix, glow
    float4 cExtra;   // glowWhite, contactDark, -, -
};
Texture2D gScreen : register(t0);
Texture2D gSoft   : register(t1);
Texture2D gDropT  : register(t2);
Texture2D gMistT  : register(t3);
Texture2D gWetT   : register(t4);

float2 waterAt(float2 uv) { return gDropT.SampleLevel(gLinear, uv, 0).rg + gMistT.SampleLevel(gLinear, uv, 0).rg; }

float hash12(float2 p) {
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}
float vnoise(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 w = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(hash12(i), hash12(i + float2(1, 0)), w.x), lerp(hash12(i + float2(0, 1)), hash12(i + float2(1, 1)), w.x), w.y);
}

float4 compositePS(FSOut i) : SV_Target {
    float2 uv = i.uv;
    float2 tx = cSizes.xy;
    float fade = cMisc.x;

    // fogged glass: veiling haze lifts blacks, keeps whites
    float3 sharp = gScreen.SampleLevel(gLinear, uv, 0).rgb;
    float3 soft  = gSoft.SampleLevel(gLinear, uv, 0).rgb;
    float3 b0 = lerp(sharp, soft, cMisc.z);
    float3 bg = b0 + (1.0 - b0) * cFog.rgb * cFog.a;

    // wet streaks: wiped clear, darker meniscus at the edges, breaking up as they dry
    float wet = gWetT.SampleLevel(gLinear, uv, 0).r;
    if (wet > 0.02) {
        float n1 = vnoise(float2(uv.x * cSizes.z / 6.0, uv.y * cSizes.w / 70.0));
        float trail = smoothstep(cTrail.x, cTrail.y, wet * (0.55 + 0.9 * n1));
        float wl = gWetT.SampleLevel(gLinear, uv - float2(tx.x * 2.0, 0.0), 0).r;
        float wr = gWetT.SampleLevel(gLinear, uv + float2(tx.x * 2.0, 0.0), 0).r;
        float edge = saturate(abs(wr - wl) * 3.0);
        float3 film = gScreen.SampleLevel(gLinear, uv + float2((wr - wl) * 6.0 * tx.x, 0.0), 0).rgb;
        float3 trailCol = film * (1.0 - cTrail.z) * (1.0 - cTrail.w * edge);
        bg = lerp(bg, trailCol, trail);
    }

    float2 c = waterAt(uv);
    float aa = max(fwidth(c.r), 1e-4) * 0.8;
    float T = cDrop.x;
    if (c.r < T - aa * 2.0) return float4(bg * fade, fade);

    const float o = 1.5;
    float hl = waterAt(uv - float2(tx.x * o, 0.0)).g;
    float hr = waterAt(uv + float2(tx.x * o, 0.0)).g;
    float hu = waterAt(uv - float2(0.0, tx.y * o)).g;
    float hd = waterAt(uv + float2(0.0, tx.y * o)).g;
    float2 g = float2(hr - hl, hd - hu) / (2.0 * o);
    float3 n = normalize(float3(-g * cDrop.y, 1.0));      // n.xy points outward, +y = down

    float cover = smoothstep(T - aa, T + aa, c.r);
    float rEst = c.g / max(c.r, 1e-3) * 0.9;

    // refraction: a convex drop flips and shrinks what is behind it
    float2 off = -n.xy * (cDrop.z + cDrop.w * rEst);
    float2 ruv = uv + off * tx;
    float3 rs = gScreen.SampleLevel(gLinear, ruv, 0).rgb;
    float3 rb = gSoft.SampleLevel(gLinear, ruv, 0).rgb;
    float3 refr = lerp(rs, rb, 0.15);

    float rim = 1.0 - n.z;
    float body = cShade.x * (1.0 - smoothstep(0.03, cShade.y, rim));
    float3 dc = refr * body;

    float lower = smoothstep(0.10, 0.32, n.y) * (1.0 - smoothstep(0.50, 0.78, n.y));
    float centred = 1.0 - smoothstep(0.18, 0.50, abs(n.x));
    float inner = (1.0 - smoothstep(0.15, 0.40, rim)) * centred;
    dc += lerp(rb * 1.3, float3(1, 1, 1), cExtra.x) * (lower * inner * cMisc.w);

    float3 L = normalize(float3(-0.35, -0.85, 0.80));
    float3 Hv = normalize(L + float3(0.0, 0.0, 1.0));
    dc += pow(saturate(dot(n, Hv)), cShade.w) * cShade.z;

    float contact = 1.0 - smoothstep(T, T + 0.12, c.r);
    dc *= 1.0 - cExtra.y * contact;

    float3 col = lerp(bg, dc, cover);
    return float4(col * fade, fade);
}
)HLSL";
