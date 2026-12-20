// GL programs and drawing primitives. All drawing happens inside Hyprland's render pass,
// so every piece of GL state we touch is either shadowed through Hyprland's setters or restored.
#include "globals.hpp"

using namespace Render;
using namespace Render::GL;

namespace hc {

    // ------------------------------------------------------------------ shader sources
    static const char* VERT_QUAD = R"#(#version 300 es
precision highp float;
uniform mat3 proj;
in vec2 pos;
in vec2 texcoord;
out vec2 v_uv;
void main() {
    gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
    v_uv = texcoord;
}
)#";

    static const char* FRAG_GRID = R"#(#version 300 es
precision highp float;
in vec2 v_uv;
uniform vec2  uMon;
uniform vec2  uCam;
uniform float uZoom;
uniform float uScale;
uniform float uSpacing;
uniform float uDotR;
uniform vec2  uLight;
uniform float uLightOn;
uniform float uLightR;
uniform float uTime;
uniform vec4  uBg;
uniform vec4  uBgEdge;
uniform vec4  uDot;
uniform vec4  uLightCol;
uniform vec4  uAccent;
uniform vec4  uAccent2;
uniform float uReveal;
uniform float uRevealMode;
uniform vec2  uRevealO;
uniform float uAlpha;
uniform float uBoost;
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

// coverage, light, shade for one level of dots
vec4 dotsLevel(vec2 local, float spacing, float rPx) {
    vec2 c  = uCam + (local - uMon * 0.5) / uZoom;
    vec2 gi = floor(c / spacing + 0.5);
    vec2 g  = gi * spacing;
    vec2 q  = (g - uCam) * uZoom + uMon * 0.5;
    vec2 dv = (local - q) * uScale;
    float dPx = length(dv);
    vec2 toL  = uLight - q;
    float H   = uLightR * 0.38;
    float dl2 = dot(toL, toL);
    float I   = pow((H * H) / (dl2 + H * H), 1.6) * uLightOn;
    float r   = rPx * (1.0 + 0.65 * I);
    float cov = clamp(r + 0.5 - dPx, 0.0, 1.0);
    // tiny hemispherical bump lit by the cursor
    vec2  o    = dv / max(r, 0.6);
    float zz   = sqrt(max(0.0, 1.0 - dot(o, o)));
    vec3  n    = normalize(vec3(o, zz + 0.25));
    vec3  L    = normalize(vec3(toL * uScale, H * uScale * 0.6));
    float diff = 0.35 + 0.65 * max(dot(n, L), 0.0);
    // per-dot twinkle so the field feels alive
    float tw = 0.85 + 0.15 * sin(uTime * 1.3 + hash12(gi) * 6.2831);
    return vec4(cov, I, diff, tw);
}

void main() {
    vec2 local = v_uv * uMon;

    float minPx = 21.0;
    float lvl   = log(minPx / (uSpacing * uZoom)) / log(4.0);
    float k     = floor(lvl);
    float t     = lvl - k;
    float s0    = uSpacing * pow(4.0, k);
    float s1    = s0 * 4.0;
    float rPx   = max(uDotR * uScale, 0.75);

    vec4 a = dotsLevel(local, s0, rPx);
    vec4 b = dotsLevel(local, s1, rPx * 1.12);
    float fa = 1.0 - smoothstep(0.15, 1.0, t);

    // background: theme dark with a soft pool of light under the cursor
    vec2  toL  = uLight - local;
    float Hw   = uLightR * 1.15;
    float Iw   = pow((Hw * Hw) / (dot(toL, toL) + Hw * Hw), 1.25) * uLightOn;
    vec2  uvc  = v_uv - 0.5;
    float vig  = smoothstep(0.35, 0.95, length(uvc * vec2(1.0, uMon.y / uMon.x) * 1.55));
    vec3  bg   = mix(uBg.rgb, uBgEdge.rgb, vig * 0.85);
    bg += uLightCol.rgb * Iw * 0.055;

    // dots
    float ambient = uDot.a * (1.0 + uBoost);
    float aA = a.x * fa * (ambient * a.w + a.y * 0.85) ;
    float aB = b.x * (ambient * b.w * 1.15 + b.y * 0.9);
    vec3  cA = mix(uDot.rgb, uLightCol.rgb, clamp(a.y * 1.3, 0.0, 1.0)) * mix(1.0, a.z * 1.25, clamp(a.y * 2.0, 0.0, 1.0));
    vec3  cB = mix(uDot.rgb, uLightCol.rgb, clamp(b.y * 1.3, 0.0, 1.0)) * mix(1.0, b.z * 1.25, clamp(b.y * 2.0, 0.0, 1.0));
    vec3 col = bg;
    col = mix(col, cA, clamp(aA, 0.0, 1.0));
    col = mix(col, cB, clamp(aB, 0.0, 1.0));

    float alpha = 1.0;
    vec3  glow  = vec3(0.0);
    if (uReveal >= 0.0) {
        float d      = length(local - uRevealO);
        float feather = 90.0;
        float inside = 1.0 - smoothstep(uReveal - feather, uReveal, d);
        alpha        = uRevealMode > 0.0 ? inside : 1.0 - inside;
        float e      = (d - uReveal);
        float ring   = exp(-(e * e) / (2.0 * 22.0 * 22.0));
        float wake   = exp(-max(-e, 0.0) / 140.0) * step(e, 0.0);
        // a scanning grid materializes right behind the wave front
        vec2  c    = uCam + (local - uMon * 0.5) / uZoom;
        vec2  gl   = abs(fract(c / s1 + 0.5) - 0.5) * s1 * uZoom * uScale;
        float line = 1.0 - smoothstep(0.0, 1.2, min(gl.x, gl.y));
        float sweep = 0.5 + 0.5 * sin(atan(local.y - uRevealO.y, local.x - uRevealO.x) * 6.0 + uTime * 4.0);
        glow = mix(uAccent.rgb, uAccent2.rgb, sweep) * (ring * 0.9 + line * wake * 0.35);
        col += uLightCol.rgb * wake * 0.08 * (uRevealMode > 0.0 ? 1.0 : 0.0);
    }

    col += (hash12(gl_FragCoord.xy + fract(uTime)) - 0.5) / 255.0;
    alpha *= uAlpha;
    vec4 outc = vec4(col * alpha + glow * uAlpha, clamp(alpha + dot(glow, vec3(0.33)) * 0.5 * uAlpha, 0.0, 1.0));
    fragColor   = outc;
    mirrorColor = outc;
}
)#";

    static const char* FRAG_PRIM = R"#(#version 300 es
precision highp float;
in vec2 v_uv;
uniform int   uMode;
uniform vec2  uSize;
uniform vec4  uColor;
uniform vec4  uColor2;
uniform vec2  uA;
uniform vec2  uB;
uniform float uRadius;
uniform float uThick;
uniform float uGlow;
uniform float uRound;
uniform float uIntensity;
uniform float uTime;
uniform float uDash;
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
float sdSeg(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}

void main() {
    vec2 p = v_uv * uSize;
    vec2 c = uSize * 0.5;
    float a = 0.0;
    vec3 col = uColor.rgb;
    float colA = uColor.a;

    if (uMode == 0) { // radial glow
        float d = length(p - c) / (min(uSize.x, uSize.y) * 0.5);
        a = exp(-d * d * uGlow) * (1.0 - smoothstep(0.8, 1.0, d)) * uIntensity;
        col = mix(uColor2.rgb, uColor.rgb, exp(-d * d * uGlow * 3.0));
    } else if (uMode == 1) { // ring
        float d = length(p - c);
        float e = abs(d - uRadius);
        float core = clamp(uThick * 0.5 + 0.5 - e, 0.0, 1.0);
        float halo = exp(-(e * e) / (2.0 * uGlow * uGlow + 1e-3)) * 0.55;
        a = (core + halo * uIntensity);
    } else if (uMode == 2 || uMode == 3) { // rounded rect outline / fill, glow margin = uGlow
        vec2 hs = uSize * 0.5 - vec2(uGlow);
        float d = sdRoundBox(p - c, hs, uRound);
        if (uMode == 3) {
            a = clamp(0.5 - d, 0.0, 1.0);
        } else {
            float e = abs(d + uThick * 0.5);
            float core = clamp(uThick * 0.5 + 0.5 - e, 0.0, 1.0);
            float halo = uGlow > 0.0 ? exp(-max(d, 0.0) / (uGlow * 0.35)) * step(0.0, d) * 0.5 + exp(-max(-d, 0.0) / (uGlow * 0.25)) * step(d, 0.0) * 0.18 : 0.0;
            a = core + halo * uIntensity;
        }
    } else if (uMode == 4) { // segment with glow
        float d = sdSeg(p, uA, uB) - uThick * 0.5;
        float core = clamp(0.5 - d, 0.0, 1.0);
        float halo = uGlow > 0.0 ? exp(-max(d, 0.0) / uGlow) * 0.6 : 0.0;
        a = core + halo * uIntensity;
    } else if (uMode == 5) { // marching ants rect (outline thickness uThick)
        vec2 hs = uSize * 0.5 - vec2(uGlow);
        float d = sdRoundBox(p - c, hs, uRound);
        float e = abs(d + uThick * 0.5);
        float core = clamp(uThick * 0.5 + 0.5 - e, 0.0, 1.0);
        // perimeter coordinate
        vec2 q = p - c;
        float per = (abs(q.x) / max(hs.x, 1.0) > abs(q.y) / max(hs.y, 1.0)) ? (q.y * sign(q.x)) : (-q.x * sign(q.y));
        float dash = step(0.5, fract((per + (q.x + q.y) * 0.0) / uDash - uTime * 1.2));
        col = mix(uColor2.rgb, uColor.rgb, dash);
        float halo = uGlow > 0.0 ? exp(-abs(d) / (uGlow * 0.4)) * 0.35 : 0.0;
        a = core + halo * uIntensity;
    } else if (uMode == 6) { // lock-on reticle: rotating corner brackets + circle
        vec2 q = p - c;
        float R = uRadius;
        float ang = uTime * 1.6;
        mat2 rot = mat2(cos(ang), -sin(ang), sin(ang), cos(ang));
        vec2 rq = rot * q;
        float circle = abs(length(q) - R * 0.72);
        float cc = clamp(uThick * 0.5 + 0.5 - circle, 0.0, 1.0) * 0.8;
        // brackets: square of size R with gaps in the middle of each side
        vec2 aq = abs(rq);
        float sq = abs(max(aq.x, aq.y) - R);
        float gap = step(R * 0.45, min(aq.x, aq.y));
        float br = clamp(uThick + 0.5 - sq, 0.0, 1.0) * gap;
        // crosshair ticks
        float tick = 0.0;
        tick += clamp(uThick * 0.5 + 0.5 - abs(q.x), 0.0, 1.0) * step(R * 0.85, abs(q.y)) * step(abs(q.y), R * 1.25);
        tick += clamp(uThick * 0.5 + 0.5 - abs(q.y), 0.0, 1.0) * step(R * 0.85, abs(q.x)) * step(abs(q.x), R * 1.25);
        float halo = exp(-circle / (uGlow + 1e-3)) * 0.35;
        a = max(max(cc, br), tick) + halo * uIntensity;
    } else if (uMode == 7) { // AA disc
        float d = length(p - c) - uRadius;
        a = clamp(0.5 - d, 0.0, 1.0);
    } else if (uMode == 9) { // soft shadow of a rounded rect inset by uGlow
        vec2 hs = uSize * 0.5 - vec2(uGlow);
        float d = sdRoundBox(p - c, hs, uRound);
        a = (1.0 - smoothstep(-uGlow * 0.6, uGlow, d)) * uIntensity;
    } else if (uMode == 8) { // ellipse fill
        vec2 q = (p - c) / max(c, vec2(1.0));
        float k = length(q);
        float d = (k - 1.0) * min(c.x, c.y);
        a = clamp(0.5 - d, 0.0, 1.0);
    }
    a = clamp(a, 0.0, 1.0) * colA;
    vec4 o = vec4(col * a, a);
    fragColor = o;
    mirrorColor = o;
}
)#";

    static const char* VERT_RIBBON = R"#(#version 300 es
precision highp float;
uniform mat3 proj;
uniform vec2 uScreen;
in vec2 pos;
in vec3 attr; // across, along, alpha
out vec3 v_attr;
void main() {
    gl_Position = vec4(proj * vec3(pos / uScreen, 1.0), 1.0);
    v_attr = attr;
}
)#";

    static const char* FRAG_RIBBON = R"#(#version 300 es
precision highp float;
in vec3 v_attr;
uniform vec4 uC0;
uniform vec4 uC1;
uniform float uSoft;
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;
void main() {
    float x = abs(v_attr.x);
    float prof = uSoft > 0.5 ? exp(-x * x * 3.2) * (1.0 - smoothstep(0.85, 1.0, x)) : (1.0 - smoothstep(1.0 - max(uSoft, 0.08), 1.0, x));
    vec4 c = mix(uC0, uC1, clamp(v_attr.y, 0.0, 1.0));
    float a = prof * v_attr.z * c.a;
    vec4 o = vec4(c.rgb * a, a);
    fragColor = o;
    mirrorColor = o;
}
)#";

    static const char* VERT_PARTICLE = R"#(#version 300 es
precision highp float;
uniform mat3 proj;
uniform vec2 uScreen;
in vec2 pos;        // corner -1..1
in vec4 inst0;      // x, y, r, soft (pixels)
in vec4 inst1;      // premultiplied rgba
out vec2 v_c;
out vec4 v_col;
out float v_soft;
void main() {
    vec2 p = inst0.xy + pos * inst0.z;
    gl_Position = vec4(proj * vec3(p / uScreen, 1.0), 1.0);
    v_c = pos;
    v_col = inst1;
    v_soft = inst0.w;
}
)#";

    static const char* FRAG_PARTICLE = R"#(#version 300 es
precision highp float;
in vec2 v_c;
in vec4 v_col;
in float v_soft;
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;
void main() {
    float d = length(v_c);
    float a = v_soft > 0.0 ? exp(-d * d * v_soft) * (1.0 - smoothstep(0.85, 1.0, d)) : clamp((1.0 - d) * 6.0, 0.0, 1.0);
    vec4 o = v_col * a;
    fragColor = o;
    mirrorColor = o;
}
)#";

    static const char* VERT_CAPSULE = R"#(#version 300 es
precision highp float;
uniform mat3 proj;
uniform vec2 uScreen;
in vec2 pos;       // quad corner: x in {0,1} along, y in {-1,1} across
in vec4 seg;       // x0 y0 x1 y1 (px)
in vec2 rad;       // r0 r1 (px)
in vec4 col;       // premultiplied
out vec2 v_p;
flat out vec4 v_seg;
flat out vec2 v_rad;
flat out vec4 v_col;
void main() {
    vec2 a = seg.xy, b = seg.zw;
    vec2 d = b - a;
    float L = length(d);
    vec2 dir = L > 1e-4 ? d / L : vec2(1.0, 0.0);
    vec2 nrm = vec2(-dir.y, dir.x);
    float R = max(rad.x, rad.y) + 1.5;
    vec2 p = mix(a - dir * (rad.x + 1.5), b + dir * (rad.y + 1.5), pos.x) + nrm * pos.y * R;
    gl_Position = vec4(proj * vec3(p / uScreen, 1.0), 1.0);
    v_p = p;
    v_seg = seg;
    v_rad = rad;
    v_col = col;
}
)#";

    static const char* FRAG_CAPSULE = R"#(#version 300 es
precision highp float;
in vec2 v_p;
flat in vec4 v_seg;
flat in vec2 v_rad;
flat in vec4 v_col;
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;
void main() {
    vec2 a = v_seg.xy, b = v_seg.zw;
    vec2 pa = v_p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    float r = mix(v_rad.x, v_rad.y, h);
    float d = length(pa - ba * h) - r;
    float cov = clamp(0.5 - d, 0.0, 1.0);
    vec4 o = v_col * cov;
    fragColor = o;
    mirrorColor = o;
}
)#";

    static const char* FRAG_TEX = R"#(#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D tex;
uniform vec4  uUV;       // offset.xy, size.zw
uniform vec2  uSize;     // destination size in px
uniform float uAlpha;
uniform int   uFx;
uniform float uProgress;
uniform vec2  uImpact;
uniform float uSeed;
uniform float uTime;
uniform vec2  uTexel;
uniform float uLod;
uniform float uHover;
uniform float uSelected;
uniform float uLock;
uniform float uSpawn;
uniform int   uOpaque;
uniform vec4  uAccent;
uniform vec4  uAccent2;
uniform vec4  uRed;
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1, 0)), u.x), mix(hash12(i + vec2(0, 1)), hash12(i + vec2(1, 1)), u.x), u.y);
}
float fbm(vec2 p) {
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 5; ++i) {
        v += a * vnoise(p);
        p = p * 2.03 + vec2(17.1, 9.2);
        a *= 0.5;
    }
    return v;
}

vec4 sampleTex(vec2 uv) {
    vec4 c = texture(tex, uUV.xy + uv * uUV.zw);
    if (uOpaque == 1) c.a = 1.0;
    return c;
}

vec4 sampleFiltered(vec2 uv) {
    // footprint-aware box filter for strong minification
    float n = clamp(ceil(uLod), 1.0, 6.0);
    if (n <= 1.0)
        return sampleTex(uv);
    vec4 acc = vec4(0.0);
    vec2 stepUV = uTexel * uLod / n;
    for (int y = 0; y < 6; ++y) {
        if (float(y) >= n) break;
        for (int x = 0; x < 6; ++x) {
            if (float(x) >= n) break;
            vec2 o = (vec2(float(x), float(y)) - (n - 1.0) * 0.5) * stepUV;
            acc += sampleTex(uv + o / uUV.zw);
        }
    }
    return acc / (n * n);
}

void main() {
    vec2 uv = v_uv;
    vec4 c;
    if (uFx == 2) {
        // holographic lift: chromatic split + scanlines
        float s = uProgress;
        vec2 off = vec2(0.004 * s, 0.0);
        vec4 cr = sampleFiltered(uv + off);
        vec4 cg = sampleFiltered(uv);
        vec4 cb = sampleFiltered(uv - off);
        c = vec4(cr.r, cg.g, cb.b, max(cg.a, max(cr.a, cb.a)));
        float scan = 0.5 + 0.5 * sin(uv.y * uSize.y * 1.2 - uTime * 18.0);
        c.rgb *= 1.0 - 0.10 * s * scan;
        c.rgb += uAccent.rgb * 0.10 * s * c.a;
    } else if (uFx == 3 || uFx == 0) {
        c = sampleFiltered(uv);
    } else {
        c = sampleFiltered(uv);
    }

    vec2 px = uv * uSize;
    float edgeD = min(min(px.x, uSize.x - px.x), min(px.y, uSize.y - px.y));

    if (uFx == 1) {
        // killing-mode dissolve: a smouldering front spreads from the stab wound. Ahead of it the
        // content heats to a dull red, then chars to grey ash and black with glowing
        // cracks; the front itself is a thin deep-crimson ember line that leaves nothing.
        float aspect = uSize.x / max(uSize.y, 1.0);
        vec2 q = vec2(uv.x * aspect, uv.y);
        vec2 imp = vec2(uImpact.x * aspect, uImpact.y);
        float n = fbm(q * 5.5 + uSeed * 13.0);
        float n2 = fbm(q * 19.0 - uSeed * 7.0);
        float dist = length(q - imp) / max(aspect, 1.0);
        float field = dist * 0.9 + n * 0.55 + n2 * 0.12;
        float thr = uProgress * 1.75 - 0.08;
        float e = field - thr;
        float alive = smoothstep(0.0, 0.014, e);
        vec3 col = c.rgb;
        float lum = dot(col, vec3(0.299, 0.587, 0.114));
        // heat: a dull red cast creeping ahead of the front
        float heat = 1.0 - smoothstep(0.08, 0.42, e);
        col = mix(col, vec3(lum * 0.9 + 0.05, lum * 0.25, lum * 0.25) * c.a, heat * 0.55);
        // char: grey ash first, then black right before it burns away
        float ash = 1.0 - smoothstep(0.045, 0.16, e);
        float blk = 1.0 - smoothstep(0.015, 0.075, e);
        float flake = vnoise(q * 90.0 + uSeed);
        vec3 grey = vec3(0.17 + 0.20 * flake + lum * 0.12) * vec3(1.0, 0.95, 0.95) * c.a;
        col = mix(col, grey, ash * 0.9);
        col = mix(col, vec3(0.035, 0.022, 0.025) * c.a, blk * 0.95);
        // glowing cracks in the charred band
        float cr = 1.0 - abs(2.0 * vnoise(q * 34.0 + uSeed * 3.0) - 1.0);
        float crack = smoothstep(0.86, 0.98, cr) * ash * (1.0 - blk * 0.5);
        float flick = 0.75 + 0.25 * sin(uTime * 23.0 + n2 * 31.0);
        col += vec3(0.62, 0.03, 0.05) * crack * flick * c.a;
        // ember line: deep crimson with a thin hotter core
        float ember = 1.0 - smoothstep(0.0, 0.04, e);
        float core = 1.0 - smoothstep(0.0, 0.012, e);
        vec3 emberCol = mix(vec3(0.30, 0.0, 0.02), vec3(0.80, 0.05, 0.08), ember * ember) + vec3(0.35, 0.10, 0.08) * core;
        col += emberCol * ember * c.a * flick;
        float a = c.a * alive;
        vec3 outRGB = col * alive;
        // a faint smouldering rim just outside what survives
        float rim = exp(-(e * e) / 0.0006) * step(e, 0.0) * c.a;
        outRGB += vec3(0.45, 0.02, 0.04) * rim * 0.8;
        fragColor = vec4(outRGB, max(a, rim * 0.5)) * uAlpha;
        mirrorColor = fragColor;
        return;
    }

    // hover / selection / lock-on rim lighting
    vec3 add = vec3(0.0);
    if (uHover > 0.001) {
        float g = exp(-edgeD / 14.0) * uHover;
        add += uAccent.rgb * g * 0.55;
        c.rgb += uAccent.rgb * 0.035 * uHover * c.a;
    }
    if (uSelected > 0.001) {
        float border = 1.0 - smoothstep(2.0, 3.5, edgeD);
        float g = exp(-edgeD / 26.0);
        add += mix(uAccent.rgb, uAccent2.rgb, 0.5 + 0.5 * sin(uTime * 2.0 + px.x * 0.01)) * (border * 0.9 + g * 0.35) * uSelected;
        c.rgb = mix(c.rgb, c.rgb * 0.92 + uAccent.rgb * 0.08 * c.a, uSelected * 0.5);
    }
    if (uLock > 0.001) {
        float pulse = 0.65 + 0.35 * sin(uTime * 9.0);
        float border = 1.0 - smoothstep(2.0, 4.0, edgeD);
        float g = exp(-edgeD / 30.0);
        add += uRed.rgb * (border * 1.0 + g * 0.5) * uLock * pulse;
        c.rgb = mix(c.rgb, c.rgb * vec3(1.0, 0.55, 0.55), uLock * 0.45);
    }
    if (uFx == 2) {
        float rim = exp(-edgeD / 10.0) * uProgress;
        add += mix(uAccent.rgb, uAccent2.rgb, uv.y) * rim * 0.9;
    }
    if (uSpawn >= 0.0 && uSpawn < 1.0) {
        // materialize: a scan line sweeps down, content resolves behind it
        float yline = uSpawn * 1.25 - 0.1;
        float above = smoothstep(yline + 0.02, yline - 0.02, uv.y);
        float band = exp(-pow((uv.y - yline) * uSize.y / 6.0, 2.0));
        float grain = hash12(floor(px / 3.0) + floor(uTime * 30.0));
        c *= mix(0.25 + 0.25 * grain, 1.0, above);
        add += uAccent2.rgb * band * 0.9 + uAccent.rgb * exp(-edgeD / 8.0) * (1.0 - uSpawn) * 0.6;
    }
    vec4 o = vec4(c.rgb + add * max(c.a, 0.35), max(c.a, clamp(dot(add, vec3(0.33)), 0.0, 1.0))) * uAlpha;
    fragColor = o;
    mirrorColor = o;
}
)#";

    // ------------------------------------------------------------------ program management
    GLint SProgram::u(const char* name) {
        auto it = loc.find(name);
        if (it != loc.end())
            return it->second;
        const GLint l = shader ? glGetUniformLocation(shader->program(), name) : -1;
        loc[name]     = l;
        return l;
    }

    struct SGL {
        bool     tried = false, ok = false;
        SProgram grid, prim, ribbon, particle, capsule, tex;
        // custom geometry
        GLuint ribbonVao = 0, ribbonVbo = 0;
        GLuint partVao = 0, partQuad = 0, partInst = 0;
        GLuint capVao = 0, capQuad = 0, capInst = 0;
    };
    static SGL* s_gl = nullptr;

    static bool makeProgram(SProgram& p, const char* vert, const char* frag, const char* name) {
        p.shader = makeShared<CShader>();
        if (!p.shader->createProgram(vert, frag, true, false)) {
            log(std::string("shader failed: ") + name);
            p.shader.reset();
            return false;
        }
        p.ok = true;
        return true;
    }

    bool glInit() {
        if (s_gl && s_gl->tried)
            return s_gl->ok;
        if (!s_gl)
            s_gl = new SGL();
        s_gl->tried = true;

        if (!g_pHyprOpenGL) {
            log("no GL renderer");
            return false;
        }

        bool ok = true;
        ok &= makeProgram(s_gl->grid, VERT_QUAD, FRAG_GRID, "grid");
        ok &= makeProgram(s_gl->prim, VERT_QUAD, FRAG_PRIM, "prim");
        ok &= makeProgram(s_gl->ribbon, VERT_RIBBON, FRAG_RIBBON, "ribbon");
        ok &= makeProgram(s_gl->particle, VERT_PARTICLE, FRAG_PARTICLE, "particle");
        ok &= makeProgram(s_gl->capsule, VERT_CAPSULE, FRAG_CAPSULE, "capsule");
        ok &= makeProgram(s_gl->tex, VERT_QUAD, FRAG_TEX, "tex");
        if (!ok) {
            log("GL init failed");
            s_gl->ok = false;
            return false;
        }

        GLint prevVao = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);

        // ribbon: dynamic vbo of (x, y, across, along, alpha)
        {
            const GLuint prog = s_gl->ribbon.shader->program();
            glGenVertexArrays(1, &s_gl->ribbonVao);
            glBindVertexArray(s_gl->ribbonVao);
            glGenBuffers(1, &s_gl->ribbonVbo);
            g_pHyprOpenGL->bindArrayBuffer(s_gl->ribbonVbo);
            const GLint lp = glGetAttribLocation(prog, "pos"), la = glGetAttribLocation(prog, "attr");
            glEnableVertexAttribArray(lp);
            glVertexAttribPointer(lp, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
            glEnableVertexAttribArray(la);
            glVertexAttribPointer(la, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(2 * sizeof(float)));
        }
        // particles: static quad + instance buffer
        {
            const GLuint prog = s_gl->particle.shader->program();
            glGenVertexArrays(1, &s_gl->partVao);
            glBindVertexArray(s_gl->partVao);
            const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
            glGenBuffers(1, &s_gl->partQuad);
            g_pHyprOpenGL->bindArrayBuffer(s_gl->partQuad);
            glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
            const GLint lp = glGetAttribLocation(prog, "pos");
            glEnableVertexAttribArray(lp);
            glVertexAttribPointer(lp, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
            glGenBuffers(1, &s_gl->partInst);
            g_pHyprOpenGL->bindArrayBuffer(s_gl->partInst);
            const GLint l0 = glGetAttribLocation(prog, "inst0"), l1 = glGetAttribLocation(prog, "inst1");
            glEnableVertexAttribArray(l0);
            glVertexAttribPointer(l0, 4, GL_FLOAT, GL_FALSE, sizeof(SParticleGPU), (void*)0);
            glVertexAttribDivisor(l0, 1);
            glEnableVertexAttribArray(l1);
            glVertexAttribPointer(l1, 4, GL_FLOAT, GL_FALSE, sizeof(SParticleGPU), (void*)(4 * sizeof(float)));
            glVertexAttribDivisor(l1, 1);
        }
        // capsules
        {
            const GLuint prog = s_gl->capsule.shader->program();
            glGenVertexArrays(1, &s_gl->capVao);
            glBindVertexArray(s_gl->capVao);
            const float quad[] = {0, -1, 1, -1, 0, 1, 1, 1};
            glGenBuffers(1, &s_gl->capQuad);
            g_pHyprOpenGL->bindArrayBuffer(s_gl->capQuad);
            glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
            const GLint lp = glGetAttribLocation(prog, "pos");
            glEnableVertexAttribArray(lp);
            glVertexAttribPointer(lp, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
            glGenBuffers(1, &s_gl->capInst);
            g_pHyprOpenGL->bindArrayBuffer(s_gl->capInst);
            const GLint ls = glGetAttribLocation(prog, "seg"), lr = glGetAttribLocation(prog, "rad"), lc = glGetAttribLocation(prog, "col");
            glEnableVertexAttribArray(ls);
            glVertexAttribPointer(ls, 4, GL_FLOAT, GL_FALSE, sizeof(SCapsule), (void*)0);
            glVertexAttribDivisor(ls, 1);
            glEnableVertexAttribArray(lr);
            glVertexAttribPointer(lr, 2, GL_FLOAT, GL_FALSE, sizeof(SCapsule), (void*)(4 * sizeof(float)));
            glVertexAttribDivisor(lr, 1);
            glEnableVertexAttribArray(lc);
            glVertexAttribPointer(lc, 4, GL_FLOAT, GL_FALSE, sizeof(SCapsule), (void*)(6 * sizeof(float)));
            glVertexAttribDivisor(lc, 1);
        }
        glBindVertexArray(prevVao);
        g_pHyprOpenGL->bindArrayBuffer(0);

        s_gl->ok = true;
        log("GL ready");
        return true;
    }

    bool glReady() {
        return s_gl && s_gl->ok;
    }

    void glDestroy() {
        if (!s_gl)
            return;
        if (g_pHyprOpenGL)
            g_pHyprOpenGL->makeEGLCurrent();
        GLuint vaos[] = {s_gl->ribbonVao, s_gl->partVao, s_gl->capVao};
        GLuint bufs[] = {s_gl->ribbonVbo, s_gl->partQuad, s_gl->partInst, s_gl->capQuad, s_gl->capInst};
        if (s_gl->ok) {
            glDeleteVertexArrays(3, vaos);
            glDeleteBuffers(5, bufs);
        }
        for (SProgram* p : {&s_gl->grid, &s_gl->prim, &s_gl->ribbon, &s_gl->particle, &s_gl->capsule, &s_gl->tex}) {
            if (p->shader)
                p->shader->destroy();
            p->shader.reset();
        }
        delete s_gl;
        s_gl = nullptr;
    }

    // ------------------------------------------------------------------ helpers
    float pxScale(CRenderContext& ctx) {
        return ctx.m_data.pMonitor ? ctx.m_data.pMonitor->m_scale : 1.f;
    }

    Mat3x3 projFor(CRenderContext& ctx, const CBox& pixelBox) {
        CBox b = pixelBox;
        ctx.m_data.renderModif.applyToBox(b);
        return g_pHyprRenderer->projectBoxToTarget(ctx, b);
    }

    void forDamage(CRenderContext& ctx, const CBox& pixelBounds, const std::function<void()>& draw) {
        CBox b = pixelBounds;
        ctx.m_data.renderModif.applyToBox(b);
        CRegion rg = ctx.m_data.damage.copy();
        if (b.width > 0 && b.height > 0)
            rg.intersect(b.copy().expand(2).round());
        if (rg.empty())
            return;
        rg.forEachRect([&](const pixman_box32_t& r) {
            g_pHyprOpenGL->scissor(ctx, &r, ctx.m_data.transformDamage);
            draw();
        });
        g_pHyprOpenGL->disableScissor();
    }

    struct SBlendGuard {
        bool was;
        SBlendGuard(bool additive) {
            was = g_pHyprOpenGL->blendEnabled();
            g_pHyprOpenGL->blend(true);
            g_pHyprOpenGL->blendFunc(GL_ONE, additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
        }
        ~SBlendGuard() {
            g_pHyprOpenGL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            g_pHyprOpenGL->blend(was);
        }
    };

    static void setColor(GLint l, const CHyprColor& c) {
        glUniform4f(l, c.r, c.g, c.b, c.a);
    }

    static CBox toPx(const CBox& logical, float s) {
        return CBox{logical.x * s, logical.y * s, logical.w * s, logical.h * s};
    }

    // ------------------------------------------------------------------ grid
    void drawGrid(CRenderContext& ctx, const SGridParams& p) {
        if (!glInit())
            return;
        auto&       P = s_gl->grid;
        const float s = pxScale(ctx);
        const CBox  box{0, 0, p.monSize.x * s, p.monSize.y * s};
        const auto  proj = projFor(ctx, box);

        SBlendGuard bg(false);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        glUniform2f(P.u("uMon"), p.monSize.x, p.monSize.y);
        glUniform2f(P.u("uCam"), p.cam.x, p.cam.y);
        glUniform1f(P.u("uZoom"), p.zoom);
        glUniform1f(P.u("uScale"), s);
        glUniform1f(P.u("uSpacing"), cfg.gridSpacing);
        glUniform1f(P.u("uDotR"), cfg.dotRadius);
        glUniform2f(P.u("uLight"), p.light.x, p.light.y);
        glUniform1f(P.u("uLightOn"), p.lightOn * cfg.lightStrength);
        glUniform1f(P.u("uLightR"), cfg.lightRadius);
        glUniform1f(P.u("uTime"), std::fmod(p.time, 1000.0));
        setColor(P.u("uBg"), mixc(theme.bgDark, theme.bgDarker, 0.35));
        setColor(P.u("uBgEdge"), theme.bgDarker);
        setColor(P.u("uDot"), withA(mixc(theme.fg, CHyprColor{0.75, 0.75, 0.78, 1}, 0.45), 0.17));
        setColor(P.u("uLightCol"), mixc(theme.fgBright, theme.accent, 0.35));
        setColor(P.u("uAccent"), theme.accent);
        setColor(P.u("uAccent2"), theme.cyan);
        glUniform1f(P.u("uReveal"), p.reveal);
        glUniform1f(P.u("uRevealMode"), p.revealMode);
        glUniform2f(P.u("uRevealO"), p.revealOrigin.x, p.revealOrigin.y);
        glUniform1f(P.u("uAlpha"), p.alpha);
        glUniform1f(P.u("uBoost"), p.boost);

        glBindVertexArray(P.shader->getUniformLocation(SHADER_SHADER_VAO));
        forDamage(ctx, box, [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
        glBindVertexArray(0);
    }

    // ------------------------------------------------------------------ primitives
    void drawPrim(CRenderContext& ctx, const SPrim& p) {
        if (!glInit() || p.box.w <= 0 || p.box.h <= 0)
            return;
        auto&       P   = s_gl->prim;
        const float s   = pxScale(ctx);
        const CBox  box = toPx(p.box, s);
        const auto  proj = projFor(ctx, box);

        SBlendGuard bg(p.additive);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        glUniform1i(P.u("uMode"), p.mode);
        glUniform2f(P.u("uSize"), box.w, box.h);
        setColor(P.u("uColor"), p.color);
        setColor(P.u("uColor2"), p.color2);
        glUniform2f(P.u("uA"), (p.a.x - p.box.x) * s, (p.a.y - p.box.y) * s);
        glUniform2f(P.u("uB"), (p.b.x - p.box.x) * s, (p.b.y - p.box.y) * s);
        glUniform1f(P.u("uRadius"), p.radius * s);
        glUniform1f(P.u("uThick"), p.thick * s);
        glUniform1f(P.u("uGlow"), p.glow * s);
        glUniform1f(P.u("uRound"), p.round * s);
        glUniform1f(P.u("uIntensity"), p.intensity);
        glUniform1f(P.u("uTime"), std::fmod(p.time, 1000.0));
        glUniform1f(P.u("uDash"), p.dash * s);
        glBindVertexArray(P.shader->getUniformLocation(SHADER_SHADER_VAO));
        forDamage(ctx, box, [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
        glBindVertexArray(0);
    }

    // ------------------------------------------------------------------ ribbon
    void drawRibbon(CRenderContext& ctx, const std::vector<SRibbonPt>& pts, const CHyprColor& c0, const CHyprColor& c1, double softness, bool additive) {
        if (!glInit() || pts.size() < 2)
            return;
        auto&       P = s_gl->ribbon;
        const float s = pxScale(ctx);
        const auto  M = ctx.m_data.pMonitor;
        const CBox  full{0, 0, M->m_size.x * s, M->m_size.y * s};

        std::vector<float> v;
        v.reserve(pts.size() * 10);
        double minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
        for (size_t i = 0; i < pts.size(); ++i) {
            const Vector2D prev = pts[i == 0 ? 0 : i - 1].p, next = pts[i + 1 < pts.size() ? i + 1 : i].p;
            Vector2D       dir  = next - prev;
            if (vlen(dir) < 1e-6)
                dir = {1, 0};
            const Vector2D n = vperp(vnorm(dir)) * pts[i].w;
            const Vector2D a = (pts[i].p + n) * s, b = (pts[i].p - n) * s;
            v.insert(v.end(), {(float)a.x, (float)a.y, -1.f, pts[i].t, pts[i].a});
            v.insert(v.end(), {(float)b.x, (float)b.y, 1.f, pts[i].t, pts[i].a});
            minx = std::min({minx, a.x, b.x});
            miny = std::min({miny, a.y, b.y});
            maxx = std::max({maxx, a.x, b.x});
            maxy = std::max({maxy, a.y, b.y});
        }
        const auto proj = projFor(ctx, full);

        SBlendGuard bg(additive);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        glUniform2f(P.u("uScreen"), full.w, full.h);
        setColor(P.u("uC0"), c0);
        setColor(P.u("uC1"), c1);
        glUniform1f(P.u("uSoft"), softness);
        glBindVertexArray(s_gl->ribbonVao);
        g_pHyprOpenGL->bindArrayBuffer(s_gl->ribbonVbo);
        glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STREAM_DRAW);
        const GLsizei n = (GLsizei)(v.size() / 5);
        forDamage(ctx, CBox{minx, miny, maxx - minx, maxy - miny}, [n] { glDrawArrays(GL_TRIANGLE_STRIP, 0, n); });
        glBindVertexArray(0);
        g_pHyprOpenGL->bindArrayBuffer(0);
    }

    void drawPolygon(CRenderContext& ctx, const std::vector<Vector2D>& pts, const CHyprColor& color) {
        if (!glInit() || pts.size() < 3)
            return;
        auto&       P = s_gl->ribbon;
        const float s = pxScale(ctx);
        const auto  M = ctx.m_data.pMonitor;
        const CBox  full{0, 0, M->m_size.x * s, M->m_size.y * s};
        std::vector<float> v;
        v.reserve(pts.size() * 5);
        double minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
        for (auto& p : pts) {
            const Vector2D q = p * s;
            v.insert(v.end(), {(float)q.x, (float)q.y, 0.f, 0.f, 1.f});
            minx = std::min(minx, q.x);
            miny = std::min(miny, q.y);
            maxx = std::max(maxx, q.x);
            maxy = std::max(maxy, q.y);
        }
        const auto  proj = projFor(ctx, full);
        SBlendGuard bg(false);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        glUniform2f(P.u("uScreen"), full.w, full.h);
        setColor(P.u("uC0"), color);
        setColor(P.u("uC1"), color);
        glUniform1f(P.u("uSoft"), 0.0);
        glBindVertexArray(s_gl->ribbonVao);
        g_pHyprOpenGL->bindArrayBuffer(s_gl->ribbonVbo);
        glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STREAM_DRAW);
        const GLsizei n = (GLsizei)(v.size() / 5);
        forDamage(ctx, CBox{minx, miny, maxx - minx, maxy - miny}.expand(1), [n] { glDrawArrays(GL_TRIANGLE_FAN, 0, n); });
        glBindVertexArray(0);
        g_pHyprOpenGL->bindArrayBuffer(0);
    }

    // ------------------------------------------------------------------ particles
    void drawParticles(CRenderContext& ctx, const std::vector<SParticleGPU>& ps, bool additive) {
        if (!glInit() || ps.empty())
            return;
        auto&       P = s_gl->particle;
        const float s = pxScale(ctx);
        const auto  M = ctx.m_data.pMonitor;
        const CBox  full{0, 0, M->m_size.x * s, M->m_size.y * s};

        std::vector<SParticleGPU> px(ps);
        double                    minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
        for (auto& p : px) {
            p.x *= s;
            p.y *= s;
            p.r *= s;
            minx = std::min(minx, (double)p.x - p.r);
            miny = std::min(miny, (double)p.y - p.r);
            maxx = std::max(maxx, (double)p.x + p.r);
            maxy = std::max(maxy, (double)p.y + p.r);
        }
        const auto proj = projFor(ctx, full);

        SBlendGuard bg(additive);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        glUniform2f(P.u("uScreen"), full.w, full.h);
        glBindVertexArray(s_gl->partVao);
        g_pHyprOpenGL->bindArrayBuffer(s_gl->partInst);
        glBufferData(GL_ARRAY_BUFFER, px.size() * sizeof(SParticleGPU), px.data(), GL_STREAM_DRAW);
        const GLsizei n = (GLsizei)px.size();
        forDamage(ctx, CBox{minx, miny, maxx - minx, maxy - miny}, [n] { glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, n); });
        glBindVertexArray(0);
        g_pHyprOpenGL->bindArrayBuffer(0);
    }

    // ------------------------------------------------------------------ capsules (whiteboard ink)
    void drawCapsules(CRenderContext& ctx, const std::vector<SCapsule>& caps, const CBox& pixelBounds, int blend) {
        if (!glInit() || caps.empty())
            return;
        auto&       P = s_gl->capsule;
        const float s = pxScale(ctx);
        const auto  M = ctx.m_data.pMonitor;
        const CBox  full{0, 0, M->m_size.x * s, M->m_size.y * s};
        const auto  proj = projFor(ctx, full);

        SBlendGuard bg(blend == 1);
        // "lighten": overlapping capsules of one translucent stroke don't stack up (highlighter)
        struct SEq {
            bool on;
            SEq(bool o) : on(o) {
                if (on)
                    glBlendEquation(GL_MAX);
            }
            ~SEq() {
                if (on)
                    glBlendEquation(GL_FUNC_ADD);
            }
        } eq(blend == 2);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        glUniform2f(P.u("uScreen"), full.w, full.h);
        glBindVertexArray(s_gl->capVao);
        g_pHyprOpenGL->bindArrayBuffer(s_gl->capInst);
        glBufferData(GL_ARRAY_BUFFER, caps.size() * sizeof(SCapsule), caps.data(), GL_STREAM_DRAW);
        const GLsizei n = (GLsizei)caps.size();
        forDamage(ctx, pixelBounds, [n] { glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, n); });
        glBindVertexArray(0);
        g_pHyprOpenGL->bindArrayBuffer(0);
    }

    // ------------------------------------------------------------------ textures
    void drawTex(CRenderContext& ctx, const STexDraw& d) {
        if (!glInit() || !d.tex || d.tex->m_texID == 0)
            return;
        auto&       P   = s_gl->tex;
        const float s   = pxScale(ctx);
        const CBox  box = d.pixelBox ? d.box : toPx(d.box, s);
        if (box.w <= 0 || box.h <= 0)
            return;
        const auto proj = g_pHyprRenderer->projectBoxToTarget(ctx, [&] {
            CBox b = box;
            ctx.m_data.renderModif.applyToBox(b);
            return b;
        }(), Math::invertTransform(d.tex->m_transform));

        SBlendGuard bg(false);
        g_pHyprOpenGL->useShader(P.shader);
        P.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, proj.getMatrix());
        g_pHyprOpenGL->setActiveTexture(GL_TEXTURE0);
        d.tex->bind();
        d.tex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        d.tex->setTexParameter(GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glUniform1i(P.u("tex"), 0);
        glUniform4f(P.u("uUV"), d.uv.x, d.uv.y, d.uv.w, d.uv.h);
        glUniform2f(P.u("uSize"), box.w, box.h);
        glUniform1f(P.u("uAlpha"), d.alpha);
        glUniform1i(P.u("uFx"), d.fx);
        glUniform1f(P.u("uProgress"), d.progress);
        glUniform2f(P.u("uImpact"), d.impact.x, d.impact.y);
        glUniform1f(P.u("uSeed"), d.seed);
        glUniform1f(P.u("uTime"), std::fmod(d.time, 1000.0));
        const Vector2D texel = d.texel.x > 0 ? d.texel : Vector2D{1.0 / std::max(1.0, d.tex->m_size.x), 1.0 / std::max(1.0, d.tex->m_size.y)};
        glUniform2f(P.u("uTexel"), texel.x, texel.y);
        glUniform1f(P.u("uLod"), d.lod);
        glUniform1f(P.u("uHover"), d.hover);
        glUniform1f(P.u("uSelected"), d.selected);
        glUniform1f(P.u("uLock"), d.lock);
        glUniform1f(P.u("uSpawn"), d.spawn);
        glUniform1i(P.u("uOpaque"), d.tex->m_type == TEXTURE_RGBX ? 1 : 0);
        setColor(P.u("uAccent"), theme.accent);
        setColor(P.u("uAccent2"), theme.cyan);
        setColor(P.u("uRed"), CHyprColor{0.95, 0.12, 0.16, 1});
        glBindVertexArray(P.shader->getUniformLocation(SHADER_SHADER_VAO));
        forDamage(ctx, box, [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
        glBindVertexArray(0);
    }

    void drawTexSimple(CRenderContext& ctx, SP<ITexture> tex, const CBox& logicalBox, float a) {
        STexDraw d;
        d.tex   = tex;
        d.box   = logicalBox;
        d.alpha = a;
        drawTex(ctx, d);
    }

    // ------------------------------------------------------------------ cairo -> texture
    SP<ITexture> cairoToTexture(cairo_surface_t* s) {
        cairo_surface_flush(s);
        return g_pHyprRenderer->createTexture(s);
    }

    STextTex textTexture(const std::string& text, const std::string& font, double sizePt, const CHyprColor& col, double scale, int maxWidth, bool bold) {
        STextTex out;
        if (text.empty())
            return out;
        // measure
        cairo_surface_t*      tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        cairo_t*              cr  = cairo_create(tmp);
        PangoLayout*          lay = pango_cairo_create_layout(cr);
        PangoFontDescription* fd  = pango_font_description_from_string(font.c_str());
        pango_font_description_set_absolute_size(fd, sizePt * scale * PANGO_SCALE);
        if (bold)
            pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
        pango_layout_set_font_description(lay, fd);
        if (maxWidth > 0) {
            pango_layout_set_width(lay, maxWidth * scale * PANGO_SCALE);
            pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
        }
        pango_layout_set_text(lay, text.c_str(), -1);
        int w = 0, h = 0;
        pango_layout_get_pixel_size(lay, &w, &h);
        g_object_unref(lay);
        cairo_destroy(cr);
        cairo_surface_destroy(tmp);
        if (w <= 0 || h <= 0) {
            pango_font_description_free(fd);
            return out;
        }
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w + 2, h + 2);
        cr                    = cairo_create(surf);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        lay = pango_cairo_create_layout(cr);
        pango_layout_set_font_description(lay, fd);
        if (maxWidth > 0) {
            pango_layout_set_width(lay, maxWidth * scale * PANGO_SCALE);
            pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
        }
        pango_layout_set_text(lay, text.c_str(), -1);
        cairo_set_source_rgba(cr, col.r, col.g, col.b, col.a);
        cairo_move_to(cr, 1, 1);
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
        pango_font_description_free(fd);
        cairo_destroy(cr);
        out.tex  = cairoToTexture(surf);
        out.size = Vector2D{(w + 2) / scale, (h + 2) / scale};
        cairo_surface_destroy(surf);
        return out;
    }
}
