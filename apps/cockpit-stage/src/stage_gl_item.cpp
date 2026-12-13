// Stage v2.0 luminous viewport: HDR additive glow pipeline on OpenGL 3.3+ core (runs on Iris Xe Mesa).
//
//   pass 0  backdrop      rotating meridian / horizon grid with polar + equatorial ticks (3D)
//   pass 1  edges         geometry shader expands each edge into a screen-space ribbon, subdividing
//                         S^3 edges along great circles (slerp) so stereographic arcs stay exact;
//                         fragment profile = crisp anti-aliased core + gaussian glow, depth fog
//   pass 2  orbs          radial point sprites: hot core + soft halo, sized by 4D depth w and class
//   pass 3  bloom         soft-knee bright pass -> 1/2 + 1/4 resolution separable gaussian
//   pass 4  composite     obsidian radial backdrop + star dust, ACES(scene + bloom), vignette, dither
//
// Per-vertex VertexClass tags (see shm_arena.h) drive procedural animation entirely on the GPU.
// Hot-swapped arena GLSL keeps the v1 interface (aPos4 / aColorSize, uEdgePass, uMvp, ...).

#include "stage_gl_item.h"
#include "backend.h"
#include "math_engine.h"
#include "shm_arena.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QMatrix4x4>
#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFramebufferObjectFormat>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QQuickOpenGLUtils>
#include <QQuickWindow>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace {

constexpr float kTau = 6.28318530718f;

// ------------------------------------------------------------------------------------------------
// v1-compatible default program (also the template for hot-swapped arena GLSL and the LDR fallback).
// ------------------------------------------------------------------------------------------------
static const char *kDefaultVertexGlsl = R"GLSL(
#version 330 core
layout(location = 0) in vec4 aPos4;
layout(location = 1) in vec4 aColorSize;

uniform mat4 uMvp;
uniform float uRotXW;
uniform float uRotYW;
uniform float uRotZW;
uniform float uTime;
uniform float uPointScale;
uniform float uEdgePass;
uniform vec3 uAccent;

out vec3 vColor;
out float vDepth;
out float vEdgePass;

void main() {
    vec4 p = aPos4;
    float cx = cos(uRotXW), sx = sin(uRotXW);
    p.xw = vec2(p.x * cx - p.w * sx, p.x * sx + p.w * cx);
    float cy = cos(uRotYW), sy = sin(uRotYW);
    p.yw = vec2(p.y * cy - p.w * sy, p.y * sy + p.w * cy);
    float cz = cos(uRotZW), sz = sin(uRotZW);
    p.zw = vec2(p.z * cz - p.w * sz, p.z * sz + p.w * cz);
    vec3 p3 = p.xyz * (2.2 / max(0.6, 2.6 - p.w));
    gl_Position = uMvp * vec4(p3, 1.0);
    float depthFactor = clamp(1.45 - gl_Position.w * 0.22, 0.55, 1.6);
    gl_PointSize = clamp(aColorSize.w * uPointScale * depthFactor, 2.0, 40.0);
    float accentPulse = 0.06 * sin(uTime * 2.2 + p.w * 3.0);
    vColor = mix(aColorSize.rgb, uAccent, clamp(0.06 + accentPulse, 0.0, 0.2));
    vDepth = depthFactor;
    vEdgePass = uEdgePass;
}
)GLSL";

static const char *kDefaultFragmentGlsl = R"GLSL(
#version 330 core
in vec3 vColor;
in float vDepth;
in float vEdgePass;
out vec4 fragColor;
void main() {
    if (vEdgePass > 0.5) {
        fragColor = vec4(vColor * (0.75 + 0.45 * vDepth), clamp(0.45 + 0.35 * vDepth, 0.0, 0.95));
        return;
    }
    float r = length(gl_PointCoord - vec2(0.5));
    if (r > 0.5) discard;
    float core = 1.0 - smoothstep(0.10, 0.24, r);
    float halo = exp(-r * r * 22.0);
    vec3 col = vColor * (0.55 + 0.9 * halo) + vec3(0.9) * core * 0.55;
    float a = clamp(core + 0.85 * halo * (1.0 - smoothstep(0.38, 0.5, r)), 0.0, 1.0);
    fragColor = vec4(col, a);
}
)GLSL";

// ------------------------------------------------------------------------------------------------
// Luminous pipeline GLSL.
// ------------------------------------------------------------------------------------------------
static const char *kCommonGlsl = R"GLSL(
#version 330 core
uniform float uTime;
uniform vec3 uRot;          // XW, YW, ZW plane angles (targets + auto-orbit), scaled by u4D
uniform float u4D;          // 1 = native S^3 scene, 0 = planar scene (uniform stereo scale)
uniform float uScale;       // transition scale
uniform float uGrid;        // 1 = 3D backdrop (no animation / projection)
uniform vec3 uWaveCenter;
uniform float uWaveRadius;
uniform float uWaveK0;
uniform float uWaveK1;
uniform float uWaveMix;
uniform float uWaveAmp;
uniform float uRotor;

const float C_WITNESS = 1.0, C_FLOW = 2.0, C_WAVE = 3.0, C_HALO = 4.0, C_DUST = 5.0, C_ASYM = 6.0,
            C_ROTOR = 7.0, C_CONTOUR = 8.0, C_HUB = 9.0, C_PULSE = 10.0;

bool isC(float c, float k) { return abs(c - k) < 0.5; }

vec4 animate4(vec4 p, float cls, out float wave) {
    wave = 0.0;
    if (uGrid > 0.5) return p;
    if (isC(cls, C_WAVE)) {
        vec2 d = p.xz - uWaveCenter.xz;
        float th = atan(d.y, d.x);
        float ring = clamp(length(d) / max(uWaveRadius, 1e-3), 0.0, 1.0);
        wave = mix(sin(uWaveK0 * th - uTime * 1.55), sin(uWaveK1 * th - uTime * 1.55), uWaveMix);
        p.y += uWaveAmp * wave * ring;
    }
    if (isC(cls, C_ROTOR)) {
        float c = cos(uRotor), s = sin(uRotor);
        p.xz = vec2(c * p.x - s * p.z, s * p.x + c * p.z);
    }
    vec3 a = uRot * u4D;
    float cx = cos(a.x), sx = sin(a.x);
    p.xw = vec2(p.x * cx - p.w * sx, p.x * sx + p.w * cx);
    float cy = cos(a.y), sy = sin(a.y);
    p.yw = vec2(p.y * cy - p.w * sy, p.y * sy + p.w * cy);
    float cz = cos(a.z), sz = sin(a.z);
    p.zw = vec2(p.z * cz - p.w * sz, p.z * sz + p.w * cz);
    return p;
}

vec3 project3(vec4 p) {
    if (uGrid > 0.5) return p.xyz;
    return p.xyz * (2.2 / max(0.6, 2.6 - p.w * u4D)) * uScale;
}
)GLSL";

static const char *kLineVertexGlsl = R"GLSL(
layout(location = 0) in vec4 aPos4;
layout(location = 1) in vec4 aColorSize;
layout(location = 2) in float aClass;
out VS_OUT { vec4 p4; vec3 col; float cls; float vid; float wave; } vo;
void main() {
    float wv;
    vo.p4 = animate4(aPos4, aClass, wv);
    vo.col = aColorSize.rgb;
    vo.cls = aClass;
    vo.vid = float(gl_VertexID);
    vo.wave = wv;
    gl_Position = vec4(0.0);
}
)GLSL";

static const char *kLineGeometryGlsl = R"GLSL(
layout(lines) in;
layout(triangle_strip, max_vertices = 34) out;
in VS_OUT { vec4 p4; vec3 col; float cls; float vid; float wave; } gi[];
uniform mat4 uMvp;
uniform mat4 uView;
uniform vec2 uViewport;
uniform float uPx;
uniform float uFogNear;
uniform float uFogFar;
out GS_OUT {
    vec3 col; vec3 wpos; float across; float core; float glow; float along; float cls;
    float fogI; float phase; float wave;
} go;

float edgeClass(float a, float b) {
    if (isC(a, C_WITNESS) || isC(b, C_WITNESS)) return C_WITNESS;
    if (isC(a, C_FLOW) || isC(b, C_FLOW)) return C_FLOW;
    if (isC(a, C_HALO) || isC(b, C_HALO)) return C_HALO;
    if (isC(a, C_ASYM) || isC(b, C_ASYM)) return C_ASYM;
    if (isC(a, C_CONTOUR) || isC(b, C_CONTOUR)) return C_CONTOUR;
    if (isC(a, C_WAVE) || isC(b, C_WAVE)) return C_WAVE;
    if (isC(a, C_ROTOR) || isC(b, C_ROTOR)) return C_ROTOR;
    return 0.0;
}

vec4 slerp4(vec4 a, vec4 b, float om, float t) {
    float s = sin(om);
    if (s < 1e-4) return mix(a, b, t);
    return (sin((1.0 - t) * om) * a + sin(t * om) * b) / s;
}

void main() {
    int i0 = 0, i1 = 1;
    if (isC(gi[1].cls, C_WITNESS) && !isC(gi[0].cls, C_WITNESS)) { i0 = 1; i1 = 0; }  // rays flow outward
    vec4 a = gi[i0].p4, b = gi[i1].p4;
    float cls = (uGrid > 0.5) ? -1.0 : edgeClass(gi[0].cls, gi[1].cls);
    float la = length(a), lb = length(b);
    bool geo = uGrid < 0.5 && u4D > 0.5 && abs(la - 1.0) < 0.03 && abs(lb - 1.0) < 0.03;
    float om = geo ? acos(clamp(dot(a, b) / (la * lb), -1.0, 1.0)) : 0.0;
    int segs = geo ? clamp(int(om * 9.0) + 1, 1, 16) : 1;

    float coreW = 0.70, glowW = 2.10;
    if (cls < -0.5) { coreW = 0.45; glowW = 1.1; }
    else if (isC(cls, C_HALO)) { coreW = 0.50; glowW = 1.5; }
    else if (isC(cls, C_WITNESS)) { coreW = 1.05; glowW = 3.2; }
    else if (isC(cls, C_FLOW)) { coreW = 0.95; glowW = 2.9; }
    else if (isC(cls, C_ASYM)) { coreW = 0.60; glowW = 2.4; }
    else if (isC(cls, C_CONTOUR)) { coreW = 0.55; glowW = 1.8; }

    vec4 clip[17];
    vec2 scr[17];
    float fog[17];
    vec3 wp[17];
    for (int i = 0; i <= segs; ++i) {
        float t = float(i) / float(segs);
        vec4 p = geo ? slerp4(a, b, om, t) : mix(a, b, t);
        vec3 p3 = project3(p);
        wp[i] = p.xyz;
        clip[i] = uMvp * vec4(p3, 1.0);
        float vz = (uView * vec4(p3, 1.0)).z;
        fog[i] = smoothstep(uFogNear, uFogFar, -vz);
        scr[i] = clip[i].xy / max(clip[i].w, 1e-4) * 0.5 * uViewport;
    }
    for (int i = 0; i <= segs; ++i) {
        if (clip[i].w < 0.05) { EndPrimitive(); continue; }
        vec2 tng = scr[min(i + 1, segs)] - scr[max(i - 1, 0)];
        if (dot(tng, tng) < 1e-8) tng = vec2(1.0, 0.0);
        vec2 n = normalize(vec2(-tng.y, tng.x));
        float t = float(i) / float(segs);
        float f = fog[i];
        float core = coreW * uPx * mix(1.25, 0.62, f);
        float glow = glowW * uPx * mix(1.0, 0.55, f);
        float halfW = core + 2.6 * glow + uPx;
        vec2 off = n * halfW / (0.5 * uViewport) * clip[i].w;
        vec3 col = mix(gi[i0].col, gi[i1].col, t);
        float ph = mix(gi[i0].vid, gi[i1].vid, t);
        if (isC(cls, C_FLOW)) {
            // keep phase continuous across a FLOW chain when one end is a plain node
            if (!isC(gi[i0].cls, C_FLOW)) ph = mix(gi[i1].vid - 1.0, gi[i1].vid, t);
            else if (!isC(gi[i1].cls, C_FLOW)) ph = mix(gi[i0].vid, gi[i0].vid + 1.0, t);
        }
        float fi = mix(1.30, 0.14, f);
        for (int s = 0; s < 2; ++s) {
            float side = (s == 0) ? -1.0 : 1.0;
            go.col = col;
            go.wpos = wp[i];
            go.across = side * halfW;
            go.core = core;
            go.glow = glow;
            go.along = t;
            go.cls = cls;
            go.fogI = fi;
            go.phase = ph;
            go.wave = mix(gi[i0].wave, gi[i1].wave, t);
            gl_Position = clip[i] + vec4(side * off, 0.0, 0.0);
            EmitVertex();
        }
    }
    EndPrimitive();
}
)GLSL";

static const char *kLineFragmentGlsl = R"GLSL(
in GS_OUT {
    vec3 col; vec3 wpos; float across; float core; float glow; float along; float cls;
    float fogI; float phase; float wave;
} fi;
uniform float uDensity;
uniform float uFade;
uniform float uGain;
out vec4 fragColor;
void main() {
    float d = abs(fi.across);
    float core = 1.0 - smoothstep(fi.core - 0.6, fi.core + 0.9, d);
    float glow = exp(-(d * d) / (2.0 * fi.glow * fi.glow));
    float I = core * 1.05 + glow * 0.40;
    vec3 c = fi.col;
    float cls = fi.cls;
    float dens = 1.0;
    if (cls < -0.5) {
        I *= 1.0;                                   // backdrop grid: colour already carries intensity
    } else if (isC(cls, C_FLOW)) {
        float pulse = pow(0.5 + 0.5 * cos(6.28318 * (fi.phase * 0.07 - uTime * 0.85)), 10.0);
        I *= 0.50 + 2.6 * pulse;
        c = mix(c, vec3(1.0, 0.97, 0.88), 0.5 * pulse);
    } else if (isC(cls, C_WITNESS)) {
        float pulse = pow(0.5 + 0.5 * cos(6.28318 * (fi.along - uTime * 0.7)), 12.0);
        float breathe = 0.85 + 0.15 * sin(uTime * 2.4);
        I *= (0.70 + 2.3 * pulse) * breathe;
        c = mix(c, vec3(1.0, 0.92, 0.80), 0.35 * pulse);
    } else if (isC(cls, C_HALO)) {
        I *= 0.42 * (0.82 + 0.18 * sin(uTime * 1.7 + fi.along * 3.0));
    } else if (isC(cls, C_CONTOUR)) {
        float band = pow(0.5 + 0.5 * cos(fi.wpos.y * 24.0 - uTime * 1.5), 8.0);
        I *= 0.20 + 1.30 * band;
        c = mix(c, vec3(1.0), 0.25 * band);
    } else if (isC(cls, C_ASYM)) {
        float sweep = pow(0.5 + 0.5 * cos(fi.wpos.x * 4.0 - uTime * 1.1), 6.0);
        I *= (0.55 + 1.0 * sweep) * (0.9 + 0.1 * sin(uTime * 2.0));
    } else if (isC(cls, C_WAVE)) {
        float crest = max(fi.wave, 0.0);
        I *= 0.75 + 0.75 * crest;
        c = mix(c, vec3(1.0), 0.22 * crest);
        dens = uDensity;
    } else {
        dens = uDensity;
    }
    fragColor = vec4(c * I * fi.fogI * dens * uFade * uGain, 1.0);
}
)GLSL";

static const char *kPointVertexGlsl = R"GLSL(
layout(location = 0) in vec4 aPos4;
layout(location = 1) in vec4 aColorSize;
layout(location = 2) in float aClass;
uniform mat4 uMvp;
uniform mat4 uView;
uniform float uPx;
uniform float uFogNear;
uniform float uFogFar;
uniform float uMaxPoint;
out vec3 vCol;
out float vCls;
out float vFog;
out float vSeed;
void main() {
    float wv;
    vec4 p4 = animate4(aPos4, aClass, wv);
    vec3 p3 = project3(p4);
    float base = aColorSize.w;
    vCol = aColorSize.rgb;
    vCls = aClass;
    vSeed = fract(sin(float(gl_VertexID) * 12.9898) * 43758.5453);
    if (base < 0.5) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 1.0; vFog = 1.0; return; }
    gl_Position = uMvp * vec4(p3, 1.0);
    float vz = (uView * vec4(p3, 1.0)).z;
    vFog = smoothstep(uFogNear, uFogFar, -vz);
    float s = base;
    if (isC(aClass, C_WITNESS)) s *= 1.0 + 0.16 * sin(uTime * 2.4);
    else if (isC(aClass, C_HUB)) s *= 1.0 + 0.10 * sin(uTime * 1.3);
    else if (isC(aClass, C_PULSE)) s *= 1.0 + 0.35 * pow(0.5 + 0.5 * sin(uTime * 2.8 + vSeed * 6.28), 3.0);
    else if (isC(aClass, C_DUST)) s *= 0.45 + 0.85 * pow(0.5 + 0.5 * sin(uTime * 3.1 + vSeed * 6.28), 4.0);
    else if (isC(aClass, C_WAVE)) s *= 1.0 + 0.28 * max(wv, 0.0);
    s *= mix(1.0, 0.78 + 0.34 * clamp(p4.w * 0.5 + 0.5, 0.0, 1.0), u4D);  // 4D depth w
    s *= mix(1.30, 0.62, vFog);
    gl_PointSize = clamp(s * 2.6 * uPx, 1.0, uMaxPoint);
}
)GLSL";

static const char *kPointFragmentGlsl = R"GLSL(
in vec3 vCol;
in float vCls;
in float vFog;
in float vSeed;
uniform float uFade;
uniform float uGain;
out vec4 fragColor;
void main() {
    vec2 q = gl_PointCoord * 2.0 - 1.0;
    float r = length(q);
    if (r > 1.0) discard;
    float core = smoothstep(0.30, 0.10, r);
    float body = smoothstep(0.42, 0.25, r);
    float halo = exp(-r * r * 7.0) * (1.0 - smoothstep(0.80, 1.0, r));
    vec3 c = vCol;
    vec3 col = c * (body * 0.95 + halo * 0.55) + mix(c, vec3(1.0), 0.75) * core * 1.15;
    if (isC(vCls, C_WITNESS)) {
        float rr = 0.66 + 0.07 * sin(uTime * 2.4);
        col += c * exp(-pow((r - rr) / 0.05, 2.0)) * 1.3;
    } else if (isC(vCls, C_PULSE) || isC(vCls, C_HUB)) {
        float rr = fract(uTime * 0.45 + vSeed) * 0.9;
        col += c * exp(-pow((r - rr) / 0.06, 2.0)) * (1.0 - rr) * 0.9;
    }
    fragColor = vec4(col * mix(1.25, 0.20, vFog) * uFade * uGain, 1.0);
}
)GLSL";

static const char *kQuadVertexGlsl = R"GLSL(
#version 330 core
out vec2 vUv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vUv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

static const char *kBrightGlsl = R"GLSL(
#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
uniform vec2 uTexel;
uniform float uThreshold;
out vec4 fragColor;
void main() {
    vec3 c = 0.25 * (texture(uTex, vUv + uTexel * vec2(-1.0, -1.0)).rgb + texture(uTex, vUv + uTexel * vec2(1.0, -1.0)).rgb +
                     texture(uTex, vUv + uTexel * vec2(-1.0, 1.0)).rgb + texture(uTex, vUv + uTexel * vec2(1.0, 1.0)).rgb);
    float br = max(c.r, max(c.g, c.b));
    float soft = clamp(br - uThreshold + 0.25, 0.0, 0.5);
    soft = soft * soft / 0.5;
    float k = max(soft, br - uThreshold) / max(br, 1e-4);
    fragColor = vec4(c * k, 1.0);
}
)GLSL";

static const char *kBlurGlsl = R"GLSL(
#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
uniform vec2 uDir;   // texel step along blur axis
out vec4 fragColor;
void main() {
    vec3 c = texture(uTex, vUv).rgb * 0.2270270270;
    c += texture(uTex, vUv + uDir * 1.3846153846).rgb * 0.3162162162;
    c += texture(uTex, vUv - uDir * 1.3846153846).rgb * 0.3162162162;
    c += texture(uTex, vUv + uDir * 3.2307692308).rgb * 0.0702702703;
    c += texture(uTex, vUv - uDir * 3.2307692308).rgb * 0.0702702703;
    fragColor = vec4(c, 1.0);
}
)GLSL";

static const char *kCompositeGlsl = R"GLSL(
#version 330 core
in vec2 vUv;
uniform sampler2D uScene;
uniform sampler2D uBloom1;
uniform sampler2D uBloom2;
uniform vec3 uBgCenter;
uniform vec3 uBgEdge;
uniform vec3 uAccent;
uniform vec2 uRes;
uniform float uTime;
uniform float uBloomK;
uniform float uExposure;
out vec4 fragColor;
float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
vec3 aces(vec3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}
void main() {
    vec2 p = (vUv - 0.5) * vec2(uRes.x / max(uRes.y, 1.0), 1.0);
    float r = length(p);
    vec3 bg = mix(uBgCenter, uBgEdge, smoothstep(0.0, 1.05, r));
    bg += uAccent * 0.045 * exp(-r * r * 2.2);
    bg += vec3(0.55, 0.30, 0.85) * 0.018 * exp(-dot(p - vec2(0.55, -0.25), p - vec2(0.55, -0.25)) * 3.0);
    vec2 cell = floor(vUv * uRes / 2.0);
    float h = hash(cell);
    float star = step(0.9982, h) * (0.35 + 0.65 * fract(h * 97.13));
    star *= 0.75 + 0.25 * sin(uTime * (0.6 + 2.0 * fract(h * 13.7)) + h * 40.0);
    bg += vec3(0.62, 0.72, 0.95) * star * 0.32 * (1.0 - 0.45 * r);
    vec3 hdr = texture(uScene, vUv).rgb * uExposure +
               uBloomK * (texture(uBloom1, vUv).rgb * 0.65 + texture(uBloom2, vUv).rgb * 0.95);
    vec3 fg = aces(hdr);
    vec3 col = 1.0 - (1.0 - bg) * (1.0 - fg);
    col *= 1.0 - 0.30 * smoothstep(0.55, 1.30, r);
    col += (hash(vUv * uRes + fract(uTime) * 37.0) - 0.5) / 255.0;
    fragColor = vec4(col, 1.0);
}
)GLSL";

// ------------------------------------------------------------------------------------------------

struct Spring {
    float x = 0.0f, v = 0.0f;
    void step(float target, float omega, float zeta, float dt) {
        // semi-implicit Euler, sub-stepped for stiffness
        const int n = std::max(1, static_cast<int>(std::ceil(dt / (1.0f / 120.0f))));
        const float h = dt / static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
            v += (omega * omega * (target - x) - 2.0f * zeta * omega * v) * h;
            x += v * h;
        }
    }
};

struct GpuMesh {
    QOpenGLVertexArrayObject vao;
    QOpenGLBuffer vbo{QOpenGLBuffer::VertexBuffer};
    QOpenGLBuffer cls{QOpenGLBuffer::VertexBuffer};
    QOpenGLBuffer ebo{QOpenGLBuffer::IndexBuffer};
    int vertexCount = 0;      // incl. overlay
    int meshVertexCount = 0;  // arena vertices only (label anchors index these)
    int edgeIndexCount = 0;
    int structuralEdges = 0;
    uint32_t scene = 0, polytope = 0, steklovN = 0;
    std::vector<cockpit::Vertex4D> cpu;  // decoded (base sizes) for label projection
    std::vector<float> cpuClass;
    float fade = 1.0f, scale = 1.0f;

    ~GpuMesh() {
        vbo.destroy();
        cls.destroy();
        ebo.destroy();
        vao.destroy();
    }
};

struct SceneProfile {
    float fourD;        // u4D
    bool oscillateYaw;  // planar layouts sway instead of spinning
    float auto4D;       // auto 4D rotation speed factor
};

SceneProfile profileFor(uint32_t scene, uint32_t polytope) {
    switch (scene) {
    case cockpit::SCENE_STEKLOV_GALOIS: return {0.0f, true, 0.0f};
    case cockpit::SCENE_KAHLER_BREGMAN: return {0.35f, true, 0.6f};
    case cockpit::SCENE_DISCOVERY_HUB: return {0.45f, false, 0.5f};
    default: break;
    }
    const bool coxeter = polytope >= 5;  // A7, D8, E8, E6, E7, Leech: Petrie rosettes
    const bool planar = polytope == 2;   // A2 hexagon
    return {1.0f, coxeter || planar, coxeter ? 0.35f : 1.0f};
}

class StageGlRenderer : public QQuickFramebufferObject::Renderer, protected QOpenGLFunctions {
public:
    StageGlRenderer() {
        initializeOpenGLFunctions();
        m_clock.start();
        compileLegacy(QString::fromLatin1(kDefaultVertexGlsl), QString::fromLatin1(kDefaultFragmentGlsl), true);
        buildLuminousPipeline();
        m_quadVao.create();
        buildBackdrop();
        GLfloat range[2] = {1.0f, 64.0f};
        glGetFloatv(0x846D /* GL_ALIASED_POINT_SIZE_RANGE */, range);
        m_maxPointSize = std::max(16.0f, range[1]);
        while (glGetError() != GL_NO_ERROR) {}
    }

    ~StageGlRenderer() override {
        m_cur.reset();
        m_prev.reset();
        delete m_legacy;
        delete m_custom;
        delete m_lineProg;
        delete m_pointProg;
        delete m_brightProg;
        delete m_blurProg;
        delete m_compositeProg;
        delete m_hdr;
        delete m_bloomA;
        delete m_bloomB;
        delete m_bloomC;
        delete m_bloomD;
        m_gridVbo.destroy();
        m_gridCls.destroy();
        m_gridVao.destroy();
        m_quadVao.destroy();
    }

    QOpenGLFramebufferObject *createFramebufferObject(const QSize &size) override {
        QOpenGLFramebufferObjectFormat fmt;
        fmt.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        fmt.setSamples(m_luminous ? 0 : 4);
        return new QOpenGLFramebufferObject(size, fmt);
    }

    void synchronize(QQuickFramebufferObject *item) override {
        auto *glItem = static_cast<StageGlItem *>(item);
        if (glItem->window()) m_dpr = static_cast<float>(glItem->window()->effectiveDevicePixelRatio());
        m_accent = glItem->accentColor();
        m_bg = glItem->backgroundColor();
        m_tYaw = glItem->yaw();
        m_tPitch = glItem->pitch();
        m_tZoom = glItem->zoom();
        m_tRot = {glItem->rotXW(), glItem->rotYW(), glItem->rotZW()};
        m_autoOrbit = glItem->autoOrbit();
        m_itemSize = QSizeF(glItem->width(), glItem->height());
        m_anchorVertices = glItem->labelAnchorVertices();
        m_labelVertexCount = glItem->labelVertexCount();
        if (!m_labelOut.empty() || m_fpsDirty) {
            glItem->publishLabelPoints(m_labelOut, m_fps);
            m_fpsDirty = false;
        }

        CockpitBackend *backend = glItem->typedBackend();
        cockpit::CockpitArena *arena = backend ? backend->arenaPtr() : nullptr;
        if (!arena) {
            glItem->reportRenderStats(m_cur ? m_cur->meshVertexCount : 0, 0,
                                      backend ? QStringLiteral("no-arena") : QStringLiteral("no-backend"));
            return;
        }

        const uint64_t arenaGen = arena->generation.load(std::memory_order_acquire);
        const uint64_t arenaShaderGen = arena->shader_gen.load(std::memory_order_acquire);
        if (arenaGen != m_uploadedGen || !m_cur) {
            std::vector<cockpit::Vertex4D> v;
            std::vector<uint32_t> e;
            uint32_t fmt = cockpit::kVertexFormatPlain;
            if (StageGlItem::snapshotArenaGeometry(arena, &v, &e, &fmt)) {
                m_uploadedGen = arenaGen;
                m_pendingVerts = std::move(v);
                m_pendingEdges = std::move(e);
                m_pendingFormat = fmt;
                m_pendingScene = arena->scene_id;
                m_pendingPolytope = arena->polytope_index;
                m_pendingN = arena->steklov_n;
                m_gpuDirty = true;
                m_statVerts = static_cast<int>(m_pendingVerts.size());
                m_statEdges = static_cast<int>(m_pendingEdges.size() / 2);
            }
        }

        if (arenaShaderGen != m_compiledShaderGen && arenaShaderGen > 0) {
            for (int tries = 0; tries < 64; ++tries) {
                const uint64_t s0 = arena->seqlock.load(std::memory_order_acquire);
                if (s0 & 1ULL) continue;
                const QString vSrc = (arena->vert_shader_len > 0)
                    ? QString::fromUtf8(arena->vert_shader, static_cast<int>(std::min(arena->vert_shader_len, cockpit::kMaxShaderBytes - 1)))
                    : QString::fromLatin1(kDefaultVertexGlsl);
                const QString fSrc = (arena->frag_shader_len > 0)
                    ? QString::fromUtf8(arena->frag_shader, static_cast<int>(std::min(arena->frag_shader_len, cockpit::kMaxShaderBytes - 1)))
                    : QString::fromLatin1(kDefaultFragmentGlsl);
                const uint64_t s1 = arena->seqlock.load(std::memory_order_acquire);
                if (s0 == s1) {
                    m_pendingVertGlsl = vSrc;
                    m_pendingFragGlsl = fSrc;
                    m_shaderDirty = true;
                    m_compiledShaderGen = arenaShaderGen;
                    break;
                }
            }
        }
        glItem->reportRenderStats(m_statVerts, m_statEdges, m_shaderStatus);
    }

    void render() override {
        const float now = static_cast<float>(m_clock.nsecsElapsed() * 1e-9);
        const float dt = std::clamp(now - m_lastT, 0.0f, 0.05f);
        m_lastT = now;
        trackFps(now);

        if (m_shaderDirty) {
            m_shaderDirty = false;
            compileCustom(m_pendingVertGlsl, m_pendingFragGlsl);
        }
        if (m_gpuDirty) {
            m_gpuDirty = false;
            ingestGeometry();
        }
        stepAnimation(dt);

        QOpenGLFramebufferObject *target = framebufferObject();
        const QSize fboSize = target->size();
        if (fboSize.isEmpty()) return;

        const float aspect = static_cast<float>(fboSize.width()) / static_cast<float>(std::max(1, fboSize.height()));
        const float dist = 4.4f / std::clamp(m_zoom.x * m_zoomSwoop.x, 0.30f, 3.8f);
        QMatrix4x4 proj;
        proj.perspective(42.0f, aspect, 0.05f, 60.0f);
        QMatrix4x4 view;
        view.translate(0.0f, 0.0f, -dist);
        view.rotate(m_pitch.x * 57.29578f, 1.0f, 0.0f, 0.0f);
        view.rotate((m_yaw.x + m_yawSwoop.x + autoYaw()) * 57.29578f, 0.0f, 1.0f, 0.0f);
        m_viewMat = view;
        m_mvp = proj * view;
        m_fogNear = dist - 1.35f;
        m_fogFar = dist + 1.55f;
        m_viewport = fboSize;

        const bool luminous = m_luminous && ensureTargets(fboSize);
        if (luminous) {
            m_hdr->bind();
            glViewport(0, 0, fboSize.width(), fboSize.height());
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE);
            glEnable(0x8642);  // GL_PROGRAM_POINT_SIZE

            drawBackdrop(now);
            if (m_custom && m_customActive) {
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                if (m_cur) drawLegacyMesh(*m_cur, m_custom, now);
                glBlendFunc(GL_ONE, GL_ONE);
            } else {
                if (m_prev) drawMesh(*m_prev, now);
                if (m_cur) drawMesh(*m_cur, now);
            }
            glDisable(0x8642);
            runBloom(fboSize);
            target->bind();
            glViewport(0, 0, fboSize.width(), fboSize.height());
            glDisable(GL_BLEND);
            composite(fboSize, now);
        } else {
            target->bind();
            renderLegacyFrame(fboSize, now);
        }

        computeLabels();
        QQuickOpenGLUtils::resetOpenGLState();
        update();  // continuous procedural animation
    }

private:
    // ---------------------------------------------------------------- setup
    QOpenGLShaderProgram *link(const QString &vs, const QString &gs, const QString &fs, QString *log) {
        auto *p = new QOpenGLShaderProgram();
        p->bindAttributeLocation("aPos4", 0);
        p->bindAttributeLocation("aColorSize", 1);
        p->bindAttributeLocation("aClass", 2);
        bool ok = p->addShaderFromSourceCode(QOpenGLShader::Vertex, vs);
        if (ok && !gs.isEmpty()) ok = p->addShaderFromSourceCode(QOpenGLShader::Geometry, gs);
        ok = ok && p->addShaderFromSourceCode(QOpenGLShader::Fragment, fs) && p->link();
        if (!ok) {
            if (log) *log = p->log().left(200).simplified();
            delete p;
            return nullptr;
        }
        return p;
    }

    void buildLuminousPipeline() {
        QOpenGLContext *ctx = QOpenGLContext::currentContext();
        const bool gsOk = ctx && QOpenGLShader::hasOpenGLShaders(QOpenGLShader::Geometry, ctx);
        const QString common = QString::fromLatin1(kCommonGlsl);
        QString log;
        if (gsOk) {
            m_lineProg = link(common + QString::fromLatin1(kLineVertexGlsl), common + QString::fromLatin1(kLineGeometryGlsl),
                              common + QString::fromLatin1(kLineFragmentGlsl), &log);
            if (m_lineProg)
                m_pointProg = link(common + QString::fromLatin1(kPointVertexGlsl), {},
                                   common + QString::fromLatin1(kPointFragmentGlsl), &log);
            const QString quad = QString::fromLatin1(kQuadVertexGlsl);
            if (m_pointProg) m_brightProg = link(quad, {}, QString::fromLatin1(kBrightGlsl), &log);
            if (m_brightProg) m_blurProg = link(quad, {}, QString::fromLatin1(kBlurGlsl), &log);
            if (m_blurProg) m_compositeProg = link(quad, {}, QString::fromLatin1(kCompositeGlsl), &log);
        } else {
            log = QStringLiteral("geometry shaders unavailable");
        }
        m_luminous = m_compositeProg != nullptr;
        m_shaderStatus = m_luminous ? QStringLiteral("luminous-hdr") : QStringLiteral("legacy-ldr (%1)").arg(log);
    }

    bool ensureTargets(const QSize &size) {
        if (m_hdr && m_hdr->size() == size) return true;
        delete m_hdr; delete m_bloomA; delete m_bloomB; delete m_bloomC; delete m_bloomD;
        m_hdr = m_bloomA = m_bloomB = m_bloomC = m_bloomD = nullptr;
        constexpr GLenum kRGBA16F = 0x881A;
        auto make = [&](const QSize &s) {
            auto *f = new QOpenGLFramebufferObject(s, QOpenGLFramebufferObject::NoAttachment, GL_TEXTURE_2D, kRGBA16F);
            if (!f->isValid()) { delete f; return static_cast<QOpenGLFramebufferObject *>(nullptr); }
            glBindTexture(GL_TEXTURE_2D, f->texture());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            return f;
        };
        const QSize half(std::max(1, size.width() / 2), std::max(1, size.height() / 2));
        const QSize quarter(std::max(1, size.width() / 4), std::max(1, size.height() / 4));
        m_hdr = make(size);
        m_bloomA = make(half);
        m_bloomB = make(half);
        m_bloomC = make(quarter);
        m_bloomD = make(quarter);
        if (!m_hdr || !m_bloomA || !m_bloomB || !m_bloomC || !m_bloomD) {
            m_luminous = false;
            m_shaderStatus = QStringLiteral("legacy-ldr (float FBO unavailable)");
            return false;
        }
        return true;
    }

    void buildBackdrop() {
        // (x, y, z, 1, r, g, b, 0) per vertex for GL_LINES; colour pre-multiplied by intensity.
        std::vector<cockpit::Vertex4D> v;
        auto seg = [&v](float x0, float y0, float z0, float x1, float y1, float z1, float r, float g, float b, float a0, float a1) {
            v.push_back({x0, y0, z0, 1.0f, r * a0, g * a0, b * a0, 0.0f});
            v.push_back({x1, y1, z1, 1.0f, r * a1, g * a1, b * a1, 0.0f});
        };
        const float cr = 0.32f, cg = 0.56f, cb = 1.0f;
        constexpr int segs = 128;
        const float floorY = -1.30f;
        for (int ring = 1; ring <= 5; ++ring) {
            const float rad = 0.5f * static_cast<float>(ring);
            const float a = 0.30f - 0.045f * static_cast<float>(ring);
            for (int k = 0; k < segs; ++k) {
                const float t0 = kTau * k / segs, t1 = kTau * (k + 1) / segs;
                seg(rad * std::cos(t0), floorY, rad * std::sin(t0), rad * std::cos(t1), floorY, rad * std::sin(t1), cr, cg, cb, a, a);
            }
        }
        for (int k = 0; k < 24; ++k) {
            const float t = kTau * k / 24;
            const float a = (k % 6 == 0) ? 0.22f : 0.10f;
            seg(0.25f * std::cos(t), floorY, 0.25f * std::sin(t), 2.6f * std::cos(t), floorY, 2.6f * std::sin(t), cr, cg, cb, a, 0.0f);
        }
        // Celestial shell: equator + 3 meridians + latitude bands + polar ticks + equatorial ticks.
        const float R = 1.62f;
        for (int k = 0; k < segs; ++k) {
            const float t0 = kTau * k / segs, t1 = kTau * (k + 1) / segs;
            seg(R * std::cos(t0), 0, R * std::sin(t0), R * std::cos(t1), 0, R * std::sin(t1), 0.45f, 0.66f, 1.0f, 0.20f, 0.20f);
            for (int m = 0; m < 3; ++m) {
                const float ph = kTau * static_cast<float>(m) / 6.0f;
                const float c = std::cos(ph), s = std::sin(ph);
                seg(R * std::cos(t0) * c, R * std::sin(t0), R * std::cos(t0) * s,
                    R * std::cos(t1) * c, R * std::sin(t1), R * std::cos(t1) * s, 0.45f, 0.66f, 1.0f, 0.075f, 0.075f);
            }
            for (float lat : {-0.5f, 0.5f}) {
                const float rr = R * std::cos(lat), yy = R * std::sin(lat);
                seg(rr * std::cos(t0), yy, rr * std::sin(t0), rr * std::cos(t1), yy, rr * std::sin(t1), 0.45f, 0.66f, 1.0f, 0.05f, 0.05f);
            }
        }
        for (int k = 0; k < 72; ++k) {
            const float t = kTau * k / 72;
            const float len = (k % 18 == 0) ? 0.14f : ((k % 6 == 0) ? 0.08f : 0.04f);
            const float a = (k % 18 == 0) ? 0.55f : 0.28f;
            seg(R * std::cos(t), 0, R * std::sin(t), (R + len) * std::cos(t), 0, (R + len) * std::sin(t), 0.55f, 0.75f, 1.0f, a, a * 0.4f);
        }
        for (float pole : {-1.0f, 1.0f}) {
            const float y = pole * R;
            seg(-0.12f, y, 0, 0.12f, y, 0, 1.0f, 0.82f, 0.4f, 0.55f, 0.55f);
            seg(0, y, -0.12f, 0, y, 0.12f, 1.0f, 0.82f, 0.4f, 0.55f, 0.55f);
            seg(0, y, 0, 0, y + pole * 0.22f, 0, 1.0f, 0.82f, 0.4f, 0.5f, 0.0f);
        }
        m_gridCount = static_cast<int>(v.size());
        std::vector<float> cls(v.size(), 0.0f);
        if (!m_gridVao.create()) return;
        QOpenGLVertexArrayObject::Binder bind(&m_gridVao);
        m_gridVbo.create();
        m_gridVbo.bind();
        m_gridVbo.allocate(v.data(), static_cast<int>(v.size() * sizeof(cockpit::Vertex4D)));
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(cockpit::Vertex4D), nullptr);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(cockpit::Vertex4D), reinterpret_cast<const void *>(4 * sizeof(float)));
        m_gridCls.create();
        m_gridCls.bind();
        m_gridCls.allocate(cls.data(), static_cast<int>(cls.size() * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
    }

    // ---------------------------------------------------------------- geometry ingest + transitions
    std::unique_ptr<GpuMesh> buildGpuMesh() {
        auto m = std::make_unique<GpuMesh>();
        std::vector<cockpit::Vertex4D> verts = m_pendingVerts;
        std::vector<uint32_t> edges = m_pendingEdges;
        m->meshVertexCount = static_cast<int>(verts.size());
        m->structuralEdges = static_cast<int>(edges.size() / 2);
        const bool tagged = (m_pendingFormat == cockpit::kVertexFormatClassTagged);
        if (tagged) cockpit::appendWitnessOverlay(&verts, &edges);
        std::vector<float> cls(verts.size(), 0.0f);
        for (size_t i = 0; i < verts.size(); ++i) {
            if (tagged) {
                cls[i] = static_cast<float>(cockpit::vertexClassOf(verts[i].size));
                verts[i].size = cockpit::baseSizeOf(verts[i].size);
            }
        }
        m->vertexCount = static_cast<int>(verts.size());
        m->edgeIndexCount = static_cast<int>(edges.size());
        m->scene = m_pendingScene;
        m->polytope = m_pendingPolytope;
        m->steklovN = m_pendingN;
        uploadInto(*m, verts, cls, edges);
        m->cpu = std::move(verts);
        m->cpuClass = std::move(cls);
        return m;
    }

    void uploadInto(GpuMesh &m, const std::vector<cockpit::Vertex4D> &verts, const std::vector<float> &cls,
                    const std::vector<uint32_t> &edges) {
        if (!m.vao.isCreated() && !m.vao.create()) return;
        QOpenGLVertexArrayObject::Binder bind(&m.vao);
        if (!m.vbo.isCreated()) { m.vbo.create(); m.vbo.setUsagePattern(QOpenGLBuffer::DynamicDraw); }
        m.vbo.bind();
        m.vbo.allocate(verts.data(), static_cast<int>(verts.size() * sizeof(cockpit::Vertex4D)));
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(cockpit::Vertex4D), nullptr);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(cockpit::Vertex4D), reinterpret_cast<const void *>(4 * sizeof(float)));
        if (!m.cls.isCreated()) { m.cls.create(); m.cls.setUsagePattern(QOpenGLBuffer::DynamicDraw); }
        m.cls.bind();
        m.cls.allocate(cls.data(), static_cast<int>(cls.size() * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
        if (!m.ebo.isCreated()) { m.ebo.create(); m.ebo.setUsagePattern(QOpenGLBuffer::DynamicDraw); }
        m.ebo.bind();
        if (!edges.empty()) m.ebo.allocate(edges.data(), static_cast<int>(edges.size() * sizeof(uint32_t)));
    }

    void ingestGeometry() {
        auto next = buildGpuMesh();
        if (!m_cur) {
            m_cur = std::move(next);
            m_transition = Spring{0.0f, 0.0f};
            m_major = true;
            return;
        }
        const bool sceneSwitch = next->scene != m_cur->scene ||
                                 (next->scene == cockpit::SCENE_V120_ADE && next->polytope != m_cur->polytope);
        const bool paramSwitch = (next->scene == cockpit::SCENE_STEKLOV_GALOIS && next->steklovN != m_cur->steklovN) ||
                                 next->meshVertexCount != m_cur->meshVertexCount;
        if (sceneSwitch || paramSwitch) {
            m_prev = std::move(m_cur);
            m_cur = std::move(next);
            m_transition = Spring{0.0f, 0.0f};
            m_major = sceneSwitch;
            if (sceneSwitch) {
                m_yawSwoop = Spring{-0.85f, 0.0f};
                m_zoomSwoop = Spring{0.86f, 0.0f};
            }
        } else {
            m_cur = std::move(next);  // in-place parameter drag (e.g. gamma): no crossfade
            m_cur->fade = 1.0f;
            m_cur->scale = 1.0f;
        }
    }

    void stepAnimation(float dt) {
        m_yaw.step(m_tYaw, 13.0f, 1.0f, dt);
        m_pitch.step(m_tPitch, 13.0f, 1.0f, dt);
        m_zoom.step(m_tZoom, 10.0f, 1.0f, dt);
        for (int i = 0; i < 3; ++i) m_rot[i].step(m_tRot[i], 7.0f, 1.0f, dt);
        m_yawSwoop.step(0.0f, 3.6f, 0.92f, dt);
        m_zoomSwoop.step(1.0f, 4.2f, 0.80f, dt);
        m_orbitSpeed.step(m_autoOrbit ? 1.0f : 0.0f, 3.0f, 1.0f, dt);
        m_autoPhase += dt * std::max(0.0f, m_orbitSpeed.x);
        m_time += dt;

        if (m_major) m_transition.step(1.0f, 5.2f, 0.78f, dt);
        else m_transition.step(1.0f, 11.0f, 1.0f, dt);
        const float p = m_transition.x;
        const float pc = std::clamp(p, 0.0f, 1.0f);
        auto smooth = [](float e0, float e1, float x) {
            const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        };
        if (m_cur) {
            m_cur->fade = smooth(0.0f, 0.8f, pc);
            m_cur->scale = m_major ? 0.80f + 0.20f * p : 1.0f;
        }
        if (m_prev) {
            m_prev->fade = 1.0f - smooth(0.0f, 0.65f, pc);
            m_prev->scale = m_major ? 1.0f + 0.30f * pc : 1.0f;
            if (pc > 0.995f && std::fabs(m_transition.v) < 0.02f) m_prev.reset();
        }
    }

    float autoYaw() const {
        if (!m_cur) return m_autoPhase * 0.16f;
        const SceneProfile pr = profileFor(m_cur->scene, m_cur->polytope);
        return pr.oscillateYaw ? 0.42f * std::sin(m_autoPhase * 0.23f) : m_autoPhase * 0.16f;
    }

    std::array<float, 3> rotFor(const GpuMesh &m) const {
        const SceneProfile pr = profileFor(m.scene, m.polytope);
        return {m_rot[0].x + m_autoPhase * 0.22f * pr.auto4D, m_rot[1].x + m_autoPhase * 0.15f * pr.auto4D, m_rot[2].x};
    }

    // ---------------------------------------------------------------- drawing
    void setCommonUniforms(QOpenGLShaderProgram *p, const GpuMesh *m, float now, bool grid) {
        p->setUniformValue("uTime", m_time);
        p->setUniformValue("uGrid", grid ? 1.0f : 0.0f);
        p->setUniformValue("uMvp", grid ? m_mvp * gridModel(now) : m_mvp);
        p->setUniformValue("uView", grid ? m_viewMat * gridModel(now) : m_viewMat);
        p->setUniformValue("uViewport", QVector2D(static_cast<float>(m_viewport.width()), static_cast<float>(m_viewport.height())));
        p->setUniformValue("uPx", std::max(1.0f, m_dpr));
        p->setUniformValue("uFogNear", m_fogNear);
        p->setUniformValue("uFogFar", m_fogFar);
        p->setUniformValue("uMaxPoint", m_maxPointSize);
        const float wr = cockpit::kSteklovRingRadius;
        p->setUniformValue("uWaveCenter", QVector3D(cockpit::kSteklovRingCenter[0], cockpit::kSteklovRingCenter[1], cockpit::kSteklovRingCenter[2]));
        p->setUniformValue("uWaveRadius", wr);
        p->setUniformValue("uRotor", m_time * 0.45f);
        if (!m) {
            p->setUniformValue("u4D", 0.0f);
            p->setUniformValue("uRot", QVector3D(0, 0, 0));
            p->setUniformValue("uScale", 1.0f);
            p->setUniformValue("uFade", 1.0f);
            p->setUniformValue("uDensity", 1.0f);
            p->setUniformValue("uWaveK0", 1.0f);
            p->setUniformValue("uWaveK1", 1.0f);
            p->setUniformValue("uWaveMix", 0.0f);
            p->setUniformValue("uWaveAmp", 0.0f);
            return;
        }
        const SceneProfile pr = profileFor(m->scene, m->polytope);
        const auto r = rotFor(*m);
        p->setUniformValue("u4D", pr.fourD);
        p->setUniformValue("uRot", QVector3D(r[0], r[1], r[2]));
        p->setUniformValue("uScale", m->scale);
        p->setUniformValue("uFade", m->fade);
        p->setUniformValue("uDensity", std::clamp(std::sqrt(900.0f / static_cast<float>(std::max(1, m->structuralEdges))), 0.30f, 1.0f));
        // Steklov eigenmode tour: k = 1..kMax, 5.5 s per mode with a 1.2 s crossfade.
        const int kMax = std::max(1, std::min(static_cast<int>(m->steklovN) / 2, 6));
        const float period = 5.5f;
        const int step = static_cast<int>(m_time / period);
        const float local = m_time - static_cast<float>(step) * period;
        const float mixT = std::clamp((local - (period - 1.2f)) / 1.2f, 0.0f, 1.0f);
        p->setUniformValue("uWaveK0", static_cast<float>(1 + step % kMax));
        p->setUniformValue("uWaveK1", static_cast<float>(1 + (step + 1) % kMax));
        p->setUniformValue("uWaveMix", mixT * mixT * (3.0f - 2.0f * mixT));
        p->setUniformValue("uWaveAmp", 0.17f);
    }

    QMatrix4x4 gridModel(float) const {
        QMatrix4x4 m;
        m.rotate(m_time * 1.6f, 0.0f, 1.0f, 0.0f);  // ~1.6 deg/s: subtle rotating meridians
        return m;
    }

    void drawBackdrop(float now) {
        if (!m_lineProg || m_gridCount == 0 || !m_gridVao.isCreated()) return;
        m_lineProg->bind();
        setCommonUniforms(m_lineProg, nullptr, now, true);
        m_lineProg->setUniformValue("uGain", 0.80f);
        QOpenGLVertexArrayObject::Binder bind(&m_gridVao);
        glDrawArrays(GL_LINES, 0, m_gridCount);
        m_lineProg->release();
    }

    void drawMesh(GpuMesh &m, float now) {
        if (m.vertexCount == 0 || m.fade <= 0.002f || !m.vao.isCreated()) return;
        QOpenGLVertexArrayObject::Binder bind(&m.vao);
        if (m.edgeIndexCount > 0) {
            m_lineProg->bind();
            setCommonUniforms(m_lineProg, &m, now, false);
            m_lineProg->setUniformValue("uGain", 1.0f);
            glDrawElements(GL_LINES, m.edgeIndexCount, GL_UNSIGNED_INT, nullptr);
            m_lineProg->release();
        }
        m_pointProg->bind();
        setCommonUniforms(m_pointProg, &m, now, false);
        m_pointProg->setUniformValue("uGain", 1.0f);
        glDrawArrays(GL_POINTS, 0, m.vertexCount);
        m_pointProg->release();
    }

    void drawLegacyMesh(GpuMesh &m, QOpenGLShaderProgram *prog, float now) {
        if (m.vertexCount == 0 || !m.vao.isCreated()) return;
        QOpenGLVertexArrayObject::Binder bind(&m.vao);
        const auto r = rotFor(m);
        prog->bind();
        prog->setUniformValue("uMvp", m_mvp);
        prog->setUniformValue("uRotXW", r[0]);
        prog->setUniformValue("uRotYW", r[1]);
        prog->setUniformValue("uRotZW", r[2]);
        prog->setUniformValue("uTime", now);
        prog->setUniformValue("uPointScale", std::clamp(static_cast<float>(m_viewport.height()) / 620.0f, 0.8f, 2.4f));
        prog->setUniformValue("uAccent", QVector3D(m_accent.redF(), m_accent.greenF(), m_accent.blueF()));
        if (m.edgeIndexCount > 0) {
            prog->setUniformValue("uEdgePass", 1.0f);
            glDrawElements(GL_LINES, m.edgeIndexCount, GL_UNSIGNED_INT, nullptr);
        }
        prog->setUniformValue("uEdgePass", 0.0f);
        glDrawArrays(GL_POINTS, 0, m.meshVertexCount);
        prog->release();
    }

    void renderLegacyFrame(const QSize &size, float now) {
        glViewport(0, 0, size.width(), size.height());
        const float br = 0.35f * m_bg.redF() + 0.65f * 0.035f;
        const float bgc = 0.35f * m_bg.greenF() + 0.65f * 0.055f;
        const float bb = 0.35f * m_bg.blueF() + 0.65f * 0.105f;
        glClearColor(br, bgc, bb, 1.0f);
        glDepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(0x8642);
        QOpenGLShaderProgram *prog = (m_custom && m_customActive) ? m_custom : m_legacy;
        if (prog && m_cur) drawLegacyMesh(*m_cur, prog, now);
        glDisable(0x8642);
        glDisable(GL_BLEND);
    }

    void fullscreen() {
        QOpenGLVertexArrayObject::Binder bind(&m_quadVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    void blurPass(QOpenGLFramebufferObject *src, QOpenGLFramebufferObject *dst, float dx, float dy) {
        dst->bind();
        glViewport(0, 0, dst->width(), dst->height());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src->texture());
        m_blurProg->setUniformValue("uTex", 0);
        m_blurProg->setUniformValue("uDir", QVector2D(dx / static_cast<float>(src->width()), dy / static_cast<float>(src->height())));
        fullscreen();
    }

    void runBloom(const QSize &size) {
        glDisable(GL_BLEND);
        m_brightProg->bind();
        m_bloomA->bind();
        glViewport(0, 0, m_bloomA->width(), m_bloomA->height());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_hdr->texture());
        m_brightProg->setUniformValue("uTex", 0);
        m_brightProg->setUniformValue("uTexel", QVector2D(1.0f / static_cast<float>(size.width()), 1.0f / static_cast<float>(size.height())));
        m_brightProg->setUniformValue("uThreshold", 0.55f);
        fullscreen();
        m_brightProg->release();

        m_blurProg->bind();
        blurPass(m_bloomA, m_bloomB, 1.0f, 0.0f);
        blurPass(m_bloomB, m_bloomA, 0.0f, 1.0f);
        blurPass(m_bloomA, m_bloomC, 1.0f, 0.0f);  // downsample while blurring
        blurPass(m_bloomC, m_bloomD, 0.0f, 1.0f);
        blurPass(m_bloomD, m_bloomC, 1.6f, 0.0f);
        blurPass(m_bloomC, m_bloomD, 0.0f, 1.6f);
        m_blurProg->release();
    }

    void composite(const QSize &size, float now) {
        m_compositeProg->bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_hdr->texture());
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, m_bloomA->texture());
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, m_bloomD->texture());
        m_compositeProg->setUniformValue("uScene", 0);
        m_compositeProg->setUniformValue("uBloom1", 1);
        m_compositeProg->setUniformValue("uBloom2", 2);
        // Obsidian navy derived from the live Omarchy background, never pure black.
        const QVector3D themeBg(static_cast<float>(m_bg.redF()), static_cast<float>(m_bg.greenF()), static_cast<float>(m_bg.blueF()));
        const QVector3D navy(0.030f, 0.050f, 0.100f);
        const QVector3D centre = 0.45f * themeBg + 0.55f * navy + QVector3D(0.012f, 0.018f, 0.030f);
        const QVector3D edge = 0.25f * themeBg + 0.30f * navy;
        m_compositeProg->setUniformValue("uBgCenter", centre);
        m_compositeProg->setUniformValue("uBgEdge", edge);
        m_compositeProg->setUniformValue("uAccent", QVector3D(m_accent.redF(), m_accent.greenF(), m_accent.blueF()));
        m_compositeProg->setUniformValue("uRes", QVector2D(static_cast<float>(size.width()), static_cast<float>(size.height())));
        m_compositeProg->setUniformValue("uTime", now);
        m_compositeProg->setUniformValue("uBloomK", 0.85f);
        m_compositeProg->setUniformValue("uExposure", 1.0f);
        fullscreen();
        m_compositeProg->release();
        glActiveTexture(GL_TEXTURE0);
    }

    // ---------------------------------------------------------------- labels (CPU mirror of animate4)
    void computeLabels() {
        m_labelOut.assign(m_anchorVertices.size(), StageGlItem::LabelPoint{});
        if (!m_cur || m_cur->meshVertexCount != m_labelVertexCount || m_itemSize.isEmpty()) return;
        const GpuMesh &m = *m_cur;
        const SceneProfile pr = profileFor(m.scene, m.polytope);
        const auto r = rotFor(m);
        const float a = r[0] * pr.fourD, b = r[1] * pr.fourD, c = r[2] * pr.fourD;
        const float rotor = m_time * 0.45f;
        for (size_t i = 0; i < m_anchorVertices.size(); ++i) {
            const int vi = m_anchorVertices[i];
            if (vi < 0 || vi >= m.meshVertexCount) continue;
            const auto &v = m.cpu[static_cast<size_t>(vi)];
            float x = v.x, y = v.y, z = v.z, w = v.w;
            if (static_cast<uint32_t>(m.cpuClass[static_cast<size_t>(vi)] + 0.5f) == cockpit::VC_ROTOR) {
                const float cr = std::cos(rotor), sr = std::sin(rotor);
                const float nx = cr * x - sr * z, nz = sr * x + cr * z;
                x = nx; z = nz;
            }
            float t;
            t = x * std::cos(a) - w * std::sin(a); w = x * std::sin(a) + w * std::cos(a); x = t;
            t = y * std::cos(b) - w * std::sin(b); w = y * std::sin(b) + w * std::cos(b); y = t;
            t = z * std::cos(c) - w * std::sin(c); w = z * std::sin(c) + w * std::cos(c); z = t;
            const float k = 2.2f / std::max(0.6f, 2.6f - w * pr.fourD) * m.scale;
            const QVector4D clip = m_mvp * QVector4D(x * k, y * k, z * k, 1.0f);
            if (clip.w() < 0.05f) continue;
            const float nx = clip.x() / clip.w(), ny = clip.y() / clip.w();
            const float vz = (m_viewMat * QVector4D(x * k, y * k, z * k, 1.0f)).z();
            const float fog = std::clamp((-vz - m_fogNear) / (m_fogFar - m_fogNear), 0.0f, 1.0f);
            StageGlItem::LabelPoint lp;
            lp.x = static_cast<float>((nx * 0.5f + 0.5f) * m_itemSize.width());
            lp.y = static_cast<float>((0.5f - ny * 0.5f) * m_itemSize.height());
            const bool inside = std::fabs(nx) < 1.05f && std::fabs(ny) < 1.05f;
            lp.opacity = inside ? m.fade * (1.0f - 0.55f * fog) : 0.0f;
            m_labelOut[i] = lp;
        }
    }

    void trackFps(float now) {
        ++m_frames;
        if (now - m_fpsT0 >= 0.75f) {
            m_fps = static_cast<double>(m_frames) / static_cast<double>(now - m_fpsT0);
            m_frames = 0;
            m_fpsT0 = now;
            m_fpsDirty = true;
        }
    }

    // ---------------------------------------------------------------- legacy / hot GLSL
    void compileLegacy(const QString &vs, const QString &fs, bool) {
        QString log;
        m_legacy = link(vs, {}, fs, &log);
    }

    void compileCustom(const QString &vs, const QString &fs) {
        QString log;
        QOpenGLShaderProgram *p = link(vs, {}, fs, &log);
        if (p) {
            delete m_custom;
            m_custom = p;
            m_customActive = true;
            m_shaderStatus = QStringLiteral("hot-glsl-gen-%1").arg(static_cast<qulonglong>(m_compiledShaderGen));
        } else {
            // Fail-closed: keep the previous (or luminous) program, surface the exact compile error.
            m_shaderStatus = QStringLiteral("shader-compile-error: %1").arg(log);
        }
    }

    // GL objects
    QOpenGLShaderProgram *m_legacy = nullptr;
    QOpenGLShaderProgram *m_custom = nullptr;
    bool m_customActive = false;
    QOpenGLShaderProgram *m_lineProg = nullptr;
    QOpenGLShaderProgram *m_pointProg = nullptr;
    QOpenGLShaderProgram *m_brightProg = nullptr;
    QOpenGLShaderProgram *m_blurProg = nullptr;
    QOpenGLShaderProgram *m_compositeProg = nullptr;
    QOpenGLFramebufferObject *m_hdr = nullptr;
    QOpenGLFramebufferObject *m_bloomA = nullptr;
    QOpenGLFramebufferObject *m_bloomB = nullptr;
    QOpenGLFramebufferObject *m_bloomC = nullptr;
    QOpenGLFramebufferObject *m_bloomD = nullptr;
    QOpenGLVertexArrayObject m_gridVao;
    QOpenGLVertexArrayObject m_quadVao;
    QOpenGLBuffer m_gridVbo{QOpenGLBuffer::VertexBuffer};
    QOpenGLBuffer m_gridCls{QOpenGLBuffer::VertexBuffer};
    int m_gridCount = 0;
    bool m_luminous = false;
    float m_maxPointSize = 64.0f;

    // geometry
    std::unique_ptr<GpuMesh> m_cur;
    std::unique_ptr<GpuMesh> m_prev;
    std::vector<cockpit::Vertex4D> m_pendingVerts;
    std::vector<uint32_t> m_pendingEdges;
    uint32_t m_pendingFormat = 0, m_pendingScene = 0, m_pendingPolytope = 0, m_pendingN = 12;
    uint64_t m_uploadedGen = 0;
    uint64_t m_compiledShaderGen = 0;
    bool m_gpuDirty = false;
    bool m_shaderDirty = false;
    QString m_pendingVertGlsl, m_pendingFragGlsl;
    QString m_shaderStatus = QStringLiteral("default");
    int m_statVerts = 0, m_statEdges = 0;

    // animation state
    QElapsedTimer m_clock;
    float m_lastT = 0.0f, m_time = 0.0f, m_autoPhase = 0.0f;
    Spring m_yaw{0.52f, 0.0f}, m_pitch{0.30f, 0.0f}, m_zoom{1.0f, 0.0f};
    Spring m_rot[3] = {{0.35f, 0.0f}, {0.22f, 0.0f}, {0.10f, 0.0f}};
    Spring m_yawSwoop{0.0f, 0.0f}, m_zoomSwoop{1.0f, 0.0f}, m_orbitSpeed{1.0f, 0.0f};
    Spring m_transition{1.0f, 0.0f};
    bool m_major = true;
    float m_tYaw = 0.52f, m_tPitch = 0.30f, m_tZoom = 1.0f;
    std::array<float, 3> m_tRot = {0.35f, 0.22f, 0.10f};
    bool m_autoOrbit = true;
    QMatrix4x4 m_mvp, m_viewMat;
    float m_fogNear = 3.0f, m_fogFar = 6.0f;
    QSize m_viewport;
    float m_dpr = 1.0f;
    QColor m_accent = QColor(QStringLiteral("#FFD60A"));
    QColor m_bg = QColor(QStringLiteral("#0a1020"));

    // labels + stats
    QSizeF m_itemSize;
    std::vector<int> m_anchorVertices;
    int m_labelVertexCount = 0;
    std::vector<StageGlItem::LabelPoint> m_labelOut;
    int m_frames = 0;
    float m_fpsT0 = 0.0f;
    double m_fps = 0.0;
    bool m_fpsDirty = false;
};

}  // namespace

// =================================================================================================

StageGlItem::StageGlItem(QQuickItem *parent) : QQuickFramebufferObject(parent) {
    setMirrorVertically(true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
}

QQuickFramebufferObject::Renderer *StageGlItem::createRenderer() const {
    return new StageGlRenderer();
}

QObject *StageGlItem::backend() const {
    return m_backend;
}

void StageGlItem::setBackend(QObject *b) {
    auto *typed = qobject_cast<CockpitBackend *>(b);
    if (m_backend == typed) return;
    if (m_backend) disconnect(m_backend, nullptr, this, nullptr);
    m_backend = typed;
    if (m_backend) {
        connect(m_backend, &CockpitBackend::arenaUpdated, this, [this] { refreshStatsFromArena(); update(); });
        connect(m_backend, &CockpitBackend::sceneChanged, this, [this] { applyHeroPose(false); update(); });
        applyHeroPose(false);
    }
    refreshStatsFromArena();
    emit backendChanged();
    update();
}

void StageGlItem::applyHeroPose(bool force) {
    if (!m_backend) return;
    const int scene = m_backend->activeScene();
    const int poly = m_backend->polytopeIndex();
    if (!force && scene == m_heroScene && (scene != cockpit::SCENE_V120_ADE || poly == m_heroPolytope)) return;
    const bool first = m_heroScene < 0;
    m_heroScene = scene;
    m_heroPolytope = poly;
    float heroYaw = 0.52f, heroPitch = 0.30f, heroZoom = 1.0f;
    std::array<float, 3> rot = {0.35f, 0.22f, 0.10f};
    switch (scene) {
    case cockpit::SCENE_STEKLOV_GALOIS: heroYaw = 0.0f; heroPitch = 0.50f; heroZoom = 0.98f; rot = {0, 0, 0}; break;
    case cockpit::SCENE_KAHLER_BREGMAN: heroYaw = 0.0f; heroPitch = 0.34f; heroZoom = 0.92f; rot = {0.0f, 0.0f, 0.0f}; break;
    case cockpit::SCENE_DISCOVERY_HUB: heroYaw = 0.25f; heroPitch = 0.46f; heroZoom = 1.0f; rot = {0.2f, 0.1f, 0.0f}; break;
    default:
        if (poly >= 5) { heroYaw = 0.0f; heroPitch = 0.0f; heroZoom = 1.04f; rot = {0.0f, 0.0f, 0.0f}; }  // Petrie view
        else if (poly == 2) { heroYaw = 0.0f; heroPitch = 0.95f; heroZoom = 1.15f; rot = {0.0f, 0.0f, 0.0f}; }
        else if (poly == 3) { heroPitch = 0.42f; heroZoom = 1.10f; rot = {0.0f, 0.0f, 0.0f}; }
        break;
    }
    if (!first) {
        // Shortest way round so the swoop never spins more than half a turn.
        const float twoPi = 6.28318530718f;
        heroYaw += twoPi * std::round((m_yaw - heroYaw) / twoPi);
    }
    m_yaw = heroYaw;
    m_pitch = heroPitch;
    m_zoom = heroZoom;
    m_rotXW = rot[0];
    m_rotYW = rot[1];
    m_rotZW = rot[2];
    emit cameraChanged();
}

bool StageGlItem::snapshotArenaGeometry(const cockpit::CockpitArena *arena,
                                        std::vector<cockpit::Vertex4D> *verts,
                                        std::vector<uint32_t> *edges,
                                        uint32_t *vertexFormat) {
    if (!arena || !verts || !edges) return false;
    for (int tries = 0; tries < 64; ++tries) {
        const uint64_t s0 = arena->seqlock.load(std::memory_order_acquire);
        if (s0 & 1ULL) continue;
        const uint32_t slotIdx = arena->active_geom_slot & 1u;
        const cockpit::GeometrySlot &slot = arena->geom[slotIdx];
        const uint32_t vc = std::min(slot.vertex_count, cockpit::kMaxVertices);
        const uint32_t ec = std::min(slot.edge_index_count, cockpit::kMaxEdgeIndices) & ~1u;
        const uint32_t fmt = slot.vertex_format;
        verts->resize(vc);
        edges->resize(ec);
        if (vc > 0) std::memcpy(verts->data(), slot.vertices, static_cast<size_t>(vc) * sizeof(cockpit::Vertex4D));
        if (ec > 0) std::memcpy(edges->data(), slot.edge_indices, static_cast<size_t>(ec) * sizeof(uint32_t));
        const uint64_t s1 = arena->seqlock.load(std::memory_order_acquire);
        if (s0 == s1) {
            size_t w = 0;  // drop out-of-range pairs so the GPU never reads past the VBO
            for (size_t i = 0; i + 1 < edges->size(); i += 2) {
                if ((*edges)[i] < vc && (*edges)[i + 1] < vc) {
                    (*edges)[w++] = (*edges)[i];
                    (*edges)[w++] = (*edges)[i + 1];
                }
            }
            edges->resize(w);
            if (vertexFormat) *vertexFormat = (fmt == cockpit::kVertexFormatClassTagged) ? fmt : cockpit::kVertexFormatPlain;
            return true;
        }
    }
    return false;
}

void StageGlItem::refreshStatsFromArena() {
    cockpit::CockpitArena *arena = m_backend ? m_backend->arenaPtr() : nullptr;
    if (!arena) return;
    std::vector<cockpit::Vertex4D> v;
    std::vector<uint32_t> e;
    if (snapshotArenaGeometry(arena, &v, &e)) {
        reportRenderStats(static_cast<int>(v.size()), static_cast<int>(e.size() / 2), m_shaderStatus);
    }
}

void StageGlItem::setLabelAnchors(const QVariantList &anchors) {
    m_labelAnchors = anchors;
    m_anchorVertices.clear();
    m_anchorVertices.reserve(static_cast<size_t>(anchors.size()));
    for (const auto &a : anchors) m_anchorVertices.push_back(a.toMap().value(QStringLiteral("v"), -1).toInt());
    m_labelPoints.assign(m_anchorVertices.size(), LabelPoint{});
    emit labelAnchorsChanged();
    update();
}

void StageGlItem::setLabelVertexCount(int n) {
    if (m_labelVertexCount == n) return;
    m_labelVertexCount = n;
    emit labelAnchorsChanged();
}

qreal StageGlItem::labelX(int i) const {
    return (i >= 0 && static_cast<size_t>(i) < m_labelPoints.size()) ? m_labelPoints[static_cast<size_t>(i)].x : 0.0;
}

qreal StageGlItem::labelY(int i) const {
    return (i >= 0 && static_cast<size_t>(i) < m_labelPoints.size()) ? m_labelPoints[static_cast<size_t>(i)].y : 0.0;
}

qreal StageGlItem::labelOpacity(int i) const {
    return (i >= 0 && static_cast<size_t>(i) < m_labelPoints.size()) ? m_labelPoints[static_cast<size_t>(i)].opacity : 0.0;
}

void StageGlItem::publishLabelPoints(const std::vector<LabelPoint> &pts, double fps) {
    // Called on the render thread while the GUI thread is blocked in sync: copy, then notify queued.
    if (pts.size() == m_anchorVertices.size()) m_labelPoints = pts;
    const bool fpsChanged = std::fabs(fps - m_frameRate) > 0.25;
    m_frameRate = fps;
    QMetaObject::invokeMethod(this, [this, fpsChanged] {
        ++m_labelFrame;
        emit labelFrameChanged();
        if (fpsChanged) emit frameRateChanged();
    }, Qt::QueuedConnection);
}

void StageGlItem::setAccentColor(const QColor &c) {
    if (m_accentColor == c) return;
    m_accentColor = c;
    emit accentColorChanged();
    update();
}

void StageGlItem::setBackgroundColor(const QColor &c) {
    if (m_backgroundColor == c) return;
    m_backgroundColor = c;
    emit backgroundColorChanged();
    update();
}

void StageGlItem::setYaw(float v) { m_yaw = v; emit cameraChanged(); update(); }
void StageGlItem::setPitch(float v) { m_pitch = std::clamp(v, -1.45f, 1.45f); emit cameraChanged(); update(); }
void StageGlItem::setZoom(float v) { m_zoom = std::clamp(v, 0.35f, 3.5f); emit cameraChanged(); update(); }
void StageGlItem::setRotXW(float v) { m_rotXW = v; emit cameraChanged(); update(); }
void StageGlItem::setRotYW(float v) { m_rotYW = v; emit cameraChanged(); update(); }
void StageGlItem::setRotZW(float v) { m_rotZW = v; emit cameraChanged(); update(); }

void StageGlItem::setAutoOrbit(bool v) {
    if (m_autoOrbit == v) return;
    m_autoOrbit = v;
    emit cameraChanged();
    update();
}

void StageGlItem::recordOrbitTelemetry() {
    if (!m_backend) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastOrbitTelemetryMs < 120) return;  // throttle: ring holds 256 events
    m_lastOrbitTelemetryMs = now;
    m_backend->recordTouchTelemetry(cockpit::TELEM_TOUCH_ORBIT, m_yaw, m_pitch, m_rotXW, m_zoom,
                                    QStringLiteral("orbit"), QStringLiteral("touch-drag"));
}

void StageGlItem::orbitDelta(float dx, float dy) {
    m_yaw += dx * 0.0085f;
    m_pitch = std::clamp(m_pitch + dy * 0.0085f, -1.45f, 1.45f);
    emit cameraChanged();
    recordOrbitTelemetry();
    update();
}

void StageGlItem::fling(float vx, float vy) {
    // Inertia by target projection: the render-thread spring glides smoothly to the projected rest.
    const float carry = 0.22f;
    m_yaw += std::clamp(vx, -4000.0f, 4000.0f) * 0.0085f * carry;
    m_pitch = std::clamp(m_pitch + std::clamp(vy, -4000.0f, 4000.0f) * 0.0085f * carry * 0.6f, -1.45f, 1.45f);
    emit cameraChanged();
    update();
}

void StageGlItem::rotate4D(float dx, float dy) {
    m_rotXW += dx * 0.0075f;
    m_rotYW += dy * 0.0075f;
    emit cameraChanged();
    recordOrbitTelemetry();
    update();
}

void StageGlItem::twistZW(float degrees) {
    m_rotZW += degrees * 0.01745329f;
    emit cameraChanged();
    update();
}

void StageGlItem::pinchScale(float factor) {
    m_zoom = std::clamp(m_zoom * factor, 0.35f, 3.5f);
    emit cameraChanged();
    if (m_backend) {
        m_backend->recordTouchTelemetry(cockpit::TELEM_PINCH_ZOOM, m_zoom, factor, 0.0f, 0.0f,
                                        QStringLiteral("pinch"), QStringLiteral("touch-pinch"));
    }
    update();
}

void StageGlItem::resetCamera() {
    if (m_backend) {
        applyHeroPose(true);  // per-scene hero framing, reached by the spring the short way round
        update();
        return;
    }
    m_yaw = 0.52f;
    m_pitch = 0.30f;
    m_zoom = 1.0f;
    m_rotXW = 0.35f;
    m_rotYW = 0.22f;
    m_rotZW = 0.10f;
    emit cameraChanged();
    update();
}

void StageGlItem::reportRenderStats(int verts, int edges, const QString &shaderStatus) {
    if (m_vertexCount != verts || m_edgeCount != edges) {
        m_vertexCount = verts;
        m_edgeCount = edges;
        QMetaObject::invokeMethod(this, &StageGlItem::statsChanged, Qt::QueuedConnection);
    }
    if (m_shaderStatus != shaderStatus) {
        m_shaderStatus = shaderStatus;
        QMetaObject::invokeMethod(this, &StageGlItem::shaderStatusChanged, Qt::QueuedConnection);
    }
}
