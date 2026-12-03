// Full-screen rain-on-glass post-processing effect, applied to Main.uiGroup.
// GLSL port of the Metal/HLSL composite; GNOME renders the desktop into the effect's
// texture, so no screen capture is needed.

import GObject from 'gi://GObject';
import Shell from 'gi://Shell';
import Cogl from 'gi://Cogl';
import {MAX_DROPS, MAX_STREAKS} from './simulation.js';

export const DECLARATIONS = `
uniform sampler2D uTex;      // layer 0 = the desktop (unset sampler -> texture unit 0)
uniform vec4 uSize;          // width, height (logical px), time (s), fade
uniform vec4 uLook0;         // blurPx, fog, threshold, slope
uniform vec4 uLook1;         // refrBase, refrK, bodyGain, rimWidth
uniform vec4 uLook2;         // spec, specPow, glow, glowWhite
uniform vec4 uLook3;         // trailLo, trailHi, trailDark, trailEdge
uniform vec4 uLook4;         // contactDark, mistDensity, mistMaxR, mistLife
uniform vec4 uCounts;        // drops, streaks, fieldK, -
uniform vec4 uDrops[${MAX_DROPS}];     // x, y, r, packed shape
uniform vec4 uStreakA[${MAX_STREAKS}]; // x0, y0, x1, y1
uniform vec4 uStreakB[${MAX_STREAKS}]; // halfWidth, wetness, seed, taperLength

float rg_hash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float rg_vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 w = f * f * (3.0 - 2.0 * f);
    return mix(mix(rg_hash(i), rg_hash(i + vec2(1.0, 0.0)), w.x),
               mix(rg_hash(i + vec2(0.0, 1.0)), rg_hash(i + vec2(1.0, 1.0)), w.x), w.y);
}

// metaball field f (edge at f == threshold) and spherical-cap height h * r
vec2 rg_cap(float dd, float r, float k) {
    float f = clamp(1.0 - dd / (k * k), 0.0, 1.0);
    f *= f;
    float h = max(sqrt(max(1.3225 - dd, 0.0)) - 0.5679, 0.0);
    return vec2(f, h * r);
}

vec2 rg_drop(vec2 p, vec4 d, float k) {
    float sxq = floor(d.w / 1000.0);
    vec2 shape = vec2(sxq, d.w - sxq * 1000.0) / 500.0;
    vec2 q = (p - d.xy) / (d.z * shape);
    if (abs(q.x) > k * 1.05 || abs(q.y) > k * 1.4) return vec2(0.0);
    float top = max(-q.y, 0.0);
    q.y *= (q.y < 0.0) ? 0.87 : 0.98;     // tear shape
    q.x *= 1.0 + top * 0.16;
    return rg_cap(dot(q, q), d.z, k);
}

// condensation specks: one per 7 px cell, each living and evaporating on its own clock
vec2 rg_mist(vec2 p, float wipe) {
    const float C = 7.0;
    vec2 cell = floor(p / C);
    float t = uSize.z / uLook4.w + rg_hash(cell + 17.3);
    float phase = fract(t);
    vec2 sd = cell + floor(t) * 13.7;
    if (rg_hash(sd) > uLook4.y) return vec2(0.0);
    float r = 0.3 + (uLook4.z - 0.3) * pow(rg_hash(sd + 3.1), 2.2);
    r *= pow(sin(3.14159 * phase), 0.35);
    vec2 c = (cell + 0.5) * C + (vec2(rg_hash(sd + 5.2), rg_hash(sd + 9.4)) - 0.5) * (C - 2.0 * uLook4.z - 1.0);
    vec2 q = (p - c) / max(r, 0.05);
    return rg_cap(dot(q, q), r, uCounts.z) * (1.0 - wipe);
}

vec2 rg_field(vec2 p, float wipe) {
    vec2 acc = rg_mist(p, wipe);
    for (int i = 0; i < ${MAX_DROPS}; i++) {
        if (float(i) >= uCounts.x) break;
        acc += rg_drop(p, uDrops[i], uCounts.z);
    }
    return acc;
}

// wetness of the streaks a running drop leaves (flat-topped profile, tapered start)
float rg_wet(vec2 p) {
    float w = 0.0;
    for (int i = 0; i < ${MAX_STREAKS}; i++) {
        if (float(i) >= uCounts.y) break;
        vec4 A = uStreakA[i];
        vec4 B = uStreakB[i];
        if (p.y < min(A.y, A.w) - B.x - 2.0 || p.y > max(A.y, A.w) + B.x + 2.0) continue;
        if (p.x < min(A.x, A.z) - B.x - 4.0 || p.x > max(A.x, A.z) + B.x + 4.0) continue;
        vec2 ba = A.zw - A.xy;
        vec2 pa = p - A.xy;
        float hh = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-4), 0.0, 1.0);
        float wob = (rg_vnoise(vec2(p.y / 18.0, B.z)) - 0.5) * 1.6;
        float d = length(pa - ba * hh - vec2(wob, 0.0));
        float width = B.x;
        if (B.w > 0.0) width *= 0.35 + 0.65 * clamp(hh * length(ba) / B.w, 0.0, 1.0);
        w = max(w, (1.0 - smoothstep(0.45, 1.0, d / max(width, 0.5))) * B.y);
    }
    return w;
}
`;

export const CODE = `
vec2 uv = cogl_tex_coord_in[0].st;
vec2 res = uSize.xy;
vec2 p = uv * res;
vec2 px = 1.0 / res;
vec3 sharp = texture2D(uTex, uv).rgb;

// fogged glass: soft focus (golden-angle spiral, jittered into a frosted grain) + veiling haze
vec3 soft = sharp;
if (uLook0.x > 0.5) {
    vec3 acc = vec3(0.0);
    float wsum = 0.0;
    float rot = rg_hash(p) * 6.2831;
    for (int i = 0; i < 24; i++) {
        float fi = float(i) + 0.5;
        float rr = sqrt(fi / 24.0) * uLook0.x * 1.8;
        float ang = fi * 2.39996 + rot;
        float wgt = exp(-rr * rr / (2.0 * uLook0.x * uLook0.x));
        acc += texture2D(uTex, uv + vec2(cos(ang), sin(ang)) * rr * px).rgb * wgt;
        wsum += wgt;
    }
    soft = acc / wsum;
}
vec3 bg = soft + (1.0 - soft) * vec3(0.86, 0.88, 0.92) * uLook0.y;

// wet streaks: wiped clear, darker meniscus at the edges, breaking up as they dry
float trail = 0.0;
float wet = rg_wet(p);
if (wet > 0.02) {
    float n1 = rg_vnoise(vec2(p.x / 6.0, p.y / 70.0));
    trail = smoothstep(uLook3.x, uLook3.y, wet * (0.55 + 0.9 * n1));
    float wl = rg_wet(p - vec2(1.5, 0.0));
    float wr = rg_wet(p + vec2(1.5, 0.0));
    float edge = clamp(abs(wr - wl) * 3.0, 0.0, 1.0);
    vec3 film = texture2D(uTex, uv + vec2((wr - wl) * 4.0 * px.x, 0.0)).rgb;
    vec3 trailCol = film * (1.0 - uLook3.z) * (1.0 - uLook3.w * edge);
    bg = mix(bg, trailCol, trail);
}

// droplets: each one a tiny lens
vec2 c = rg_field(p, trail);
float aa = max(fwidth(c.x), 1e-4) * 0.8;
float T = uLook0.z;
vec3 col = bg;
if (c.x > T - aa * 2.0) {
    float hl = rg_field(p - vec2(1.0, 0.0), trail).y;
    float hr = rg_field(p + vec2(1.0, 0.0), trail).y;
    float hu = rg_field(p - vec2(0.0, 1.0), trail).y;
    float hd = rg_field(p + vec2(0.0, 1.0), trail).y;
    vec2 g = vec2(hr - hl, hd - hu) * 0.5;
    vec3 n = normalize(vec3(-g * uLook0.w, 1.0));
    float cover = smoothstep(T - aa, T + aa, c.x);
    float rEst = c.y / max(c.x, 1e-3) * 0.9;

    vec2 ruv = uv - n.xy * (uLook1.x + uLook1.y * rEst) * px;   // a convex drop flips what is behind it
    vec3 rs = texture2D(uTex, ruv).rgb;
    vec3 refr = mix(rs, mix(rs, bg, 0.5), 0.15);
    float rim = 1.0 - n.z;
    vec3 dc = refr * uLook1.z * (1.0 - smoothstep(0.03, uLook1.w, rim));

    float lower = smoothstep(0.10, 0.32, n.y) * (1.0 - smoothstep(0.50, 0.78, n.y));
    float inner = (1.0 - smoothstep(0.15, 0.40, rim)) * (1.0 - smoothstep(0.18, 0.50, abs(n.x)));
    dc += mix(rs * 1.3, vec3(1.0), uLook2.w) * (lower * inner * uLook2.z);

    vec3 Hv = normalize(normalize(vec3(-0.35, -0.85, 0.80)) + vec3(0.0, 0.0, 1.0));
    dc += pow(clamp(dot(n, Hv), 0.0, 1.0), uLook2.y) * uLook2.x;
    dc *= 1.0 - uLook4.x * (1.0 - smoothstep(T, T + 0.12, c.x));
    col = mix(bg, dc, cover);
}
cogl_color_out = vec4(mix(sharp, col, uSize.w), 1.0);
`;

const SnippetHook = Shell.SnippetHook ?? Cogl.SnippetHook;

export const RainEffect = GObject.registerClass(
class RainEffect extends Shell.GLSLEffect {
    _init() {
        super._init();
        this._loc = {};
        for (const name of ['uSize', 'uLook0', 'uLook1', 'uLook2', 'uLook3', 'uLook4', 'uCounts', 'uDrops', 'uStreakA', 'uStreakB'])
            this._loc[name] = this.get_uniform_location(name);
    }

    vfunc_build_pipeline() {
        this.add_glsl_snippet(SnippetHook.FRAGMENT, DECLARATIONS, CODE, false);
    }

    update(sim, look, fade) {
        const v = (name, values, n = 4) => this.set_uniform_float(this._loc[name], n, values);
        v('uSize', [sim.width, sim.height, sim.time, fade]);
        v('uLook0', [look.blurPx, look.fog, look.threshold, look.slope]);
        v('uLook1', [look.refrBase, look.refrK, look.bodyGain, look.rimWidth]);
        v('uLook2', [look.spec, look.specPow, look.glow, look.glowWhite]);
        v('uLook3', [look.trailLo, look.trailHi, look.trailDark, look.trailEdge]);
        v('uLook4', [look.contactDark, look.mistDensity, look.mistMaxR, look.mistLife]);
        v('uCounts', [sim.drops.length, sim.streaks.length, look.fieldK, 0]);
        v('uDrops', sim.dropUniforms());
        const [a, b] = sim.streakUniforms();
        v('uStreakA', a);
        v('uStreakB', b);
    }
});
