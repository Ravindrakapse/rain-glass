// Metal shader source, compiled at runtime (no Xcode / metal toolchain needed).
//
// Water is kept in three RG16Float height fields at output-pixel resolution:
//   drops : big drops, cleared every frame, additive (metaballs -> drops merge visually)
//   mist  : tiny condensation specks, persistent, max-blended, wiped by running drops
//   wet   : the wet streaks running drops leave behind, persistent, slowly drying
// R = unitless shape field (edge where R == threshold), G = R * radius (px) -> height for normals.

let rainShaderSource = """
#include <metal_stdlib>
using namespace metal;

struct DropInst { float4 a; float4 b; };   // a = (x, y, r, sx)  b = (sy, 0, 0, 0)   [pixels]
struct SegInst  { float4 ab; float4 wv; }; // ab = (ax, ay, bx, by)  wv = (width, strength, edge0, 0)
struct WaterU   { float2 size; float fieldK; float pad; };

constant float2 kCorners[4] = { float2(-1.0, -1.0), float2(1.0, -1.0), float2(-1.0, 1.0), float2(1.0, 1.0) };

static inline float4 toClip(float2 p, float2 size) {
    return float4(p.x / size.x * 2.0 - 1.0, 1.0 - p.y / size.y * 2.0, 0.0, 1.0);
}

// ---------------------------------------------------------------- drops (metaball height field)
struct DropOut { float4 pos [[position]]; float2 local; float r; float k; };

vertex DropOut dropVertex(uint vid [[vertex_id]], uint iid [[instance_id]],
                          const device DropInst* inst [[buffer(0)]],
                          constant WaterU& u [[buffer(1)]]) {
    DropInst d = inst[iid];
    float r = d.a.z;
    float2 shape = float2(d.a.w, d.b.x);
    float2 ext = shape * r * u.fieldK * float2(1.05, 1.35) + 1.5;
    float2 p = d.a.xy + kCorners[vid] * ext;
    DropOut o;
    o.pos = toClip(p, u.size);
    o.local = (p - d.a.xy) / (r * shape);
    o.r = r;
    o.k = u.fieldK;
    return o;
}

fragment float4 dropFragment(DropOut in [[stage_in]]) {
    float2 q = in.local;
    // Tear shape: the upper half is stretched and pinched, the lower half is round and full.
    float top = max(-q.y, 0.0);
    q.y *= (q.y < 0.0) ? 0.87 : 0.98;
    q.x *= 1.0 + top * 0.16;
    float dd = dot(q, q);
    // R: smooth metaball field (edge at dd == 1) so touching drops bridge and merge.
    float f = saturate(1.0 - dd / (in.k * in.k));
    f *= f;
    // G: spherical-cap height (contact angle ~60 deg): flat-ish middle, steep edge.
    const float c2 = 1.3225;               // 1.15^2
    float h = max(sqrt(max(c2 - dd, 0.0)) - 0.5679, 0.0);
    return float4(f, h * in.r, 0.0, 0.0);
}

// ---------------------------------------------------------------- capsules (wet streaks / wiping)
struct SegOut { float4 pos [[position]]; float2 p; float4 ab; float3 ws; };

vertex SegOut segVertex(uint vid [[vertex_id]], uint iid [[instance_id]],
                        const device SegInst* inst [[buffer(0)]],
                        constant WaterU& u [[buffer(1)]]) {
    SegInst s = inst[iid];
    float w = s.wv.x;
    float2 mn = min(s.ab.xy, s.ab.zw) - w - 1.5;
    float2 mx = max(s.ab.xy, s.ab.zw) + w + 1.5;
    float2 c = kCorners[vid] * 0.5 + 0.5;
    float2 p = mix(mn, mx, c);
    SegOut o;
    o.pos = toClip(p, u.size);
    o.p = p;
    o.ab = s.ab;
    o.ws = s.wv.xyz;
    return o;
}

fragment float4 segFragment(SegOut in [[stage_in]]) {
    float2 a = in.ab.xy, b = in.ab.zw;
    float2 pa = in.p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-4));
    float d = length(pa - ba * h) / max(in.ws.x, 1e-3);
    float v = (1.0 - smoothstep(in.ws.z, 1.0, d)) * in.ws.y;
    return float4(v, v, v, v);
}

// ---------------------------------------------------------------- full-screen helpers
struct FSOut { float4 pos [[position]]; float2 uv; };

vertex FSOut fsVertex(uint vid [[vertex_id]]) {
    float2 uv = float2(float((vid << 1) & 2), float(vid & 2));
    FSOut o;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}

// Output is ignored; the blend state multiplies the destination by the blend colour (drying).
fragment float4 decayFragment(FSOut in [[stage_in]]) { return float4(0.0); }

// ---------------------------------------------------------------- final composite
struct CompU {
    float4 sizes;   // 1/W, 1/H, W, H
    float4 fog;     // rgb, amount
    float4 drop;    // threshold, slope, refrBase(px), refrK
    float4 shade;   // bodyGain, rimWidth, spec, specPow
    float4 trail;   // lo, hi, darken, edgeDarken
    float4 misc;    // fade, time, blurMix, glow
    float4 extra;   // glowWhite, contactDark, -, -
};

static inline float2 waterAt(texture2d<float> a, texture2d<float> b, sampler s, float2 uv) {
    return a.sample(s, uv).rg + b.sample(s, uv).rg;
}

static inline float hash12(float2 p) {
    float3 p3 = fract(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

static inline float vnoise(float2 p) {
    float2 i = floor(p), f = fract(p);
    float2 w = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + float2(1, 0)), w.x),
               mix(hash12(i + float2(0, 1)), hash12(i + float2(1, 1)), w.x), w.y);
}

fragment float4 compositeFragment(FSOut in [[stage_in]],
                                  texture2d<float> screenTex [[texture(0)]],
                                  texture2d<float> blurTex   [[texture(1)]],
                                  texture2d<float> dropTex   [[texture(2)]],
                                  texture2d<float> mistTex   [[texture(3)]],
                                  texture2d<float> wetTex    [[texture(4)]],
                                  constant CompU& u [[buffer(0)]]) {
    constexpr sampler ls(filter::linear, address::clamp_to_edge);
    float2 uv = in.uv;
    float2 tx = u.sizes.xy;
    float fade = u.misc.x;

    // ---- fogged glass: condensation scatters light, so everything is soft and lifted towards grey
    float3 sharp = screenTex.sample(ls, uv).rgb;
    float3 soft  = blurTex.sample(ls, uv).rgb;
    float3 b0 = mix(sharp, soft, u.misc.z);
    float3 bg = b0 + (1.0 - b0) * u.fog.rgb * u.fog.a;          // veiling haze: lifts blacks, keeps whites

    // ---- wet streaks: the running drop wiped the fog off, so the screen shows through clear,
    //      true blacks and sharp text, edged by a darker meniscus. They break up as they dry.
    float wet = wetTex.sample(ls, uv).r;
    if (wet > 0.02) {
        float n1 = vnoise(float2(uv.x * u.sizes.z / 6.0, uv.y * u.sizes.w / 70.0));
        float trail = smoothstep(u.trail.x, u.trail.y, wet * (0.55 + 0.9 * n1));
        float wl = wetTex.sample(ls, uv - float2(tx.x * 2.0, 0.0)).r;
        float wr = wetTex.sample(ls, uv + float2(tx.x * 2.0, 0.0)).r;
        float edge = saturate(abs(wr - wl) * 3.0);
        float3 film = screenTex.sample(ls, uv + float2((wr - wl) * 6.0 * tx.x, 0.0)).rgb;
        float3 trailCol = film * (1.0 - u.trail.z) * (1.0 - u.trail.w * edge);
        bg = mix(bg, trailCol, trail);
    }

    // ---- droplets
    float2 c = waterAt(dropTex, mistTex, ls, uv);
    float aa = max(fwidth(c.r), 1e-4) * 0.8;
    float T = u.drop.x;
    if (c.r < T - aa * 2.0) {
        return float4(bg * fade, fade);
    }

    const float o = 1.5;
    float hl = waterAt(dropTex, mistTex, ls, uv - float2(tx.x * o, 0.0)).g;
    float hr = waterAt(dropTex, mistTex, ls, uv + float2(tx.x * o, 0.0)).g;
    float hu = waterAt(dropTex, mistTex, ls, uv - float2(0.0, tx.y * o)).g;
    float hd = waterAt(dropTex, mistTex, ls, uv + float2(0.0, tx.y * o)).g;
    float2 g = float2(hr - hl, hd - hu) / (2.0 * o);
    float3 n = normalize(float3(-g * u.drop.y, 1.0));      // n.xy points outward, +y = down

    float cover = smoothstep(T - aa, T + aa, c.r);
    float rEst = c.g / max(c.r, 1e-3) * 0.9;

    // Refraction: a convex drop flips and shrinks what is behind it.
    float2 off = -n.xy * (u.drop.z + u.drop.w * rEst);
    float2 ruv = uv + off * tx;
    float3 rs = screenTex.sample(ls, ruv).rgb;
    float3 rb = blurTex.sample(ls, ruv).rgb;
    float3 refr = mix(rs, rb, 0.15);

    float rim = 1.0 - n.z;
    // Most of a drop on a vertical screen reflects the dim room: only the middle passes the screen through.
    float body = u.shade.x * (1.0 - smoothstep(0.03, u.shade.y, rim));
    float3 dc = refr * body;

    // Light from above is focused into a bright spot in the lower half of the drop.
    float lower = smoothstep(0.10, 0.32, n.y) * (1.0 - smoothstep(0.50, 0.78, n.y));
    float centred = 1.0 - smoothstep(0.18, 0.50, abs(n.x));
    float inner = (1.0 - smoothstep(0.15, 0.40, rim)) * centred;
    float glow = lower * inner * u.misc.w;
    dc += mix(rb * 1.3, float3(1.0), u.extra.x) * glow;

    // Small sharp glint, upper left.
    float3 L = normalize(float3(-0.35, -0.85, 0.80));
    float3 Hv = normalize(L + float3(0.0, 0.0, 1.0));
    dc += pow(saturate(dot(n, Hv)), u.shade.w) * u.shade.z;

    float contact = 1.0 - smoothstep(T, T + 0.12, c.r);
    dc *= 1.0 - u.extra.y * contact;

    float3 col = mix(bg, dc, cover);
    return float4(col * fade, fade);
}
"""
