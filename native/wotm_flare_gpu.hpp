// ABOUTME: GPU lens flare occlusion and rendering via a depth texture (WebGL2 and desktop GL 3.3, zero CPU depth readback).
// ABOUTME: Pure math helpers (depth threshold, depth texture format mapping, per-layer cutoffs) are unit-tested without a GL context.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace wotm::flaregpu {

// Matches particleLensFlareRender's fptoui conversion (wotm_fx.hpp).
inline uint32_t fptoui(float v) {
    return v <= 0.f ? 0u : v >= 4294967040.f ? 0xFFFFFFFFu : uint32_t(v);
}

// Reference CPU GS Z from a GL depth sample d in [0, 1], matching Particles::drawFlares.
inline uint32_t refGsZ(float d, float zScale, float zOff, double zn, double zf) {
    if (d >= 1.f) return 0u;
    const double ndc = 2.0 * double(d) - 1.0;
    const double W = 2.0 * zn * zf / (zf + zn - ndc * (zf - zn));
    const double z = double(zScale) + double(zOff) / std::max(W, 1e-3);
    return uint32_t(std::clamp(z, 0.0, 16777215.0));
}

// Converts a 24-bit PS2 GS Z visibility threshold `thr` (visible iff gsZ(d) <= thr) into an equivalent GL depth
// threshold `dThr` so that a sample d in [0, 1] is visible iff (d >= 1.0 || d > dThr).
// Computed in double on CPU so GLSL highp float needs only a single comparison against the depth texture.
inline float depthThreshold(uint32_t thr, float zScale, float zOff, double zn, double zf) {
    if (thr >= 16777215u) return -1.f;
    if (!(zf > zn && zn > 0.0)) return 1.f;
    if (zOff == 0.f) {
        const uint32_t zc = uint32_t(std::clamp(double(zScale), 0.0, 16777215.0));
        return zc <= thr ? -1.f : 1.f;
    }
    if (zOff < 0.f) return 1.f;
    const double dz = (double(thr) + 1.0) - double(zScale);
    if (dz <= 0.0) return 1.f;
    const double wMin = double(zOff) / dz;
    if (wMin < std::max(zn, 1e-3)) return -1.f;
    if (wMin >= zf) return 1.f;
    const double d = (zf - zn * zf / wMin) / (zf - zn);
    return float(std::clamp(d, 0.0, 1.0));
}

// Flare rendering mode for desktop vs browser (__EMSCRIPTEN__):
// - Browser defaults to OFF (opt-in via WOTM_GPUFLARE=1) and NEVER falls back to CPU glReadPixels(GL_DEPTH_COMPONENT).
// - Desktop defaults to CPU flares; WOTM_GPUFLARE=1 opts into GPU flares with CPU fallback on init/FBO failure.
enum class DrawPolicy { Skip, Cpu, GpuWithCpuFallback, GpuOnly };

inline DrawPolicy resolveDrawPolicy(bool isEmscripten, const char *noFx, const char *noFlare, const char *gpuFlare) {
    if ((noFx && noFx[0] != '0') || (noFlare && noFlare[0] != '0')) return DrawPolicy::Skip;
    const bool wantGpu = gpuFlare && gpuFlare[0] != '0';
    if (isEmscripten) return wantGpu ? DrawPolicy::GpuOnly : DrawPolicy::Skip;
    return wantGpu ? DrawPolicy::GpuWithCpuFallback : DrawPolicy::Cpu;
}

// Chunking helpers for unbounded flare counts over a fixed-width kMaxFlares occlusion target.
inline size_t chunkCount(size_t total, size_t chunkSize) {
    return (total == 0 || chunkSize == 0) ? 0 : (total + chunkSize - 1) / chunkSize;
}

inline size_t chunkLen(size_t total, size_t offset, size_t chunkSize) {
    if (offset >= total) return 0;
    return std::min(chunkSize, total - offset);
}

// Maps the source FBO's depth renderbuffer internal format (and depth bit count when unsized) to a matching
// GL_TEXTURE_2D (internalFormat, format, type) and framebuffer attachment point so glBlitFramebuffer(GL_DEPTH_BUFFER_BIT)
// succeeds in both WebGL2 and OpenGL 3.3.
struct DepthTexFmt {
    unsigned internalFmt;
    unsigned format;
    unsigned type;
    unsigned attachment;
};

inline DepthTexFmt depthTexFormat(unsigned rbInternalFmt, int depthBits = 0) {
    constexpr unsigned kDepthComp = 0x1902;          // GL_DEPTH_COMPONENT
    constexpr unsigned kDepth16 = 0x81A5;            // GL_DEPTH_COMPONENT16
    constexpr unsigned kDepth24 = 0x81A6;            // GL_DEPTH_COMPONENT24
    constexpr unsigned kDepth32 = 0x81A7;            // GL_DEPTH_COMPONENT32 (desktop GL)
    constexpr unsigned kDepth32F = 0x8CAC;           // GL_DEPTH_COMPONENT32F
    constexpr unsigned kDepth24Stencil8 = 0x88F0;    // GL_DEPTH24_STENCIL8
    constexpr unsigned kDepth32FStencil8 = 0x8CAD;   // GL_DEPTH32F_STENCIL8
    constexpr unsigned kDepthStencil = 0x84F9;       // GL_DEPTH_STENCIL
    constexpr unsigned kUShort = 0x1403;             // GL_UNSIGNED_SHORT
    constexpr unsigned kUInt = 0x1405;               // GL_UNSIGNED_INT
    constexpr unsigned kFloat = 0x1406;              // GL_FLOAT
    constexpr unsigned kUInt248 = 0x84FA;            // GL_UNSIGNED_INT_24_8
    constexpr unsigned kFloat32UInt248Rev = 0x8DAD;  // GL_FLOAT_32_UNSIGNED_INT_24_8_REV
    constexpr unsigned kDepthAtt = 0x8D00;           // GL_DEPTH_ATTACHMENT
    constexpr unsigned kDepthStencilAtt = 0x821A;    // GL_DEPTH_STENCIL_ATTACHMENT
    switch (rbInternalFmt) {
    case kDepth16:          return {kDepth16, kDepthComp, kUShort, kDepthAtt};
    case kDepth32:          return {kDepth32, kDepthComp, kUInt, kDepthAtt};
    case kDepth32F:         return {kDepth32F, kDepthComp, kFloat, kDepthAtt};
    case kDepth24Stencil8:  return {kDepth24Stencil8, kDepthStencil, kUInt248, kDepthStencilAtt};
    case kDepth32FStencil8: return {kDepth32FStencil8, kDepthStencil, kFloat32UInt248Rev, kDepthStencilAtt};
    case kDepthComp:
        if (depthBits == 16) return {kDepth16, kDepthComp, kUShort, kDepthAtt};
        if (depthBits == 32) return {kDepth32, kDepthComp, kUInt, kDepthAtt};
        return {kDepth24, kDepthComp, kUInt, kDepthAtt};
    case kDepth24:
    default:                return {kDepth24, kDepthComp, kUInt, kDepthAtt};
    }
}

// Per-entry precomputed GPU flare state. Template parameter Spr/Fl lets unit tests call prepareEntry without raylib.
struct PrepEntry {
    int bx = 0, by = 0;
    bool inf = false;
    float dThr = 1.f;
    int debId = 0;
    bool drawOn = false;
    float x = 0.f, y = 0.f, intensity = 0.f;
    float q2Dir = 0.f, qDir = 0.f;
    float rgb[3] = {0.f, 0.f, 0.f};
    float minBright[18] = {};   // minimum `bright` needed for layer k to stay active (inf = layer never draws)
};

template <class Fl, class Spr>
inline bool prepareEntry(const Fl &fl, float cx, float cy, float vw, float vh, float zScale, float zOff, double zn, double zf,
                         const Spr *spr, int nspr, PrepEntry &out) {
    if (!(fl.flags & 0xFF)) return false;
    out = PrepEntry{};
    out.inf = (fl.flags & 0x80) != 0;
    out.bx = int(fptoui(fl.x)) - int(cx - 0.5f * vw) - 2;
    out.by = int(fptoui(fl.y)) - int(cy - 0.5f * vh);
    uint32_t thr;
    if (out.inf) {
        thr = fptoui(fl.z * 1.03125f) + 1;
    } else {
        const float fud = fl.zfudge > 1.5f ? fl.zfudge : 1.5f;
        const float d = fl.w - fud;
        thr = fptoui((zScale * d + zOff) / d);
    }
    out.dThr = depthThreshold(thr, zScale, zOff, zn, zf);
    out.debId = (fl.id && fl.id < 0x7FF) ? int(fl.id) : 0;

    out.x = fl.x;
    out.y = fl.y;
    out.intensity = fl.intensity;
    for (int j = 0; j < 3; ++j) out.rgb[j] = fl.rgb[j];

    out.drawOn = (fl.flags & 1) != 0 && fl.w != 0.f && fl.intensity > 0.f;
    float dirMul = 1.f;
    if (out.drawOn && (fl.flags & 8)) {
        const float k = ((fl.flags & 0x10) ? std::fabs(fl.dot) : std::max(fl.dot, 0.f)) + fl.bw - 1.f;
        if (!(k > 0.f) || fl.bw == 0.f) out.drawOn = false;
        else dirMul = k / fl.bw;
    }
    if (out.drawOn) {
        const float q = 1.f / fl.w;
        out.q2Dir = q * q * dirMul;
        out.qDir = q * dirMul;
    }
    // Precompute the brightness cutoff implied by earlier layers turning v[i].on off when all 3 channels < 1.
    const float kInf = std::numeric_limits<float>::infinity();
    float req = 0.f;
    for (int k = 0; k < nspr && k < 18; ++k) {
        out.minBright[k] = req;
        if (!std::isfinite(req)) continue;
        float maxC = 0.f;
        for (int j = 0; j < 3; ++j) maxC = std::max(maxC, spr[k].rgba[j] * fl.rgb[j]);
        if (k == 0) {
            if (maxC < 1.f) req = kInf;
        } else {
            const float scale = maxC * spr[k].rgba[3];
            if (!(scale > 0.f)) req = kInf;
            else req = std::max(req, 1.f / scale);
        }
    }
    return true;
}

inline const char *occVertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec2 aPos;\n"
           "layout(location = 1) in vec4 aSample;\n"
           "layout(location = 2) in float aDebId;\n"
           "flat out vec4 vSample;\n"
           "flat out float vDebId;\n"
           "void main() {\n"
           "  vSample = aSample;\n"
           "  vDebId = aDebId;\n"
           "  gl_Position = vec4(aPos, 0.0, 1.0);\n"
           "}\n";
}

inline const char *occFragmentShader() {
    return "#version 330\n"
           "flat in vec4 vSample;\n"
           "flat in float vDebId;\n"
           "uniform sampler2D uDepthTex;\n"
           "uniform sampler2D uDebounceTex;\n"
           "uniform ivec2 uFbSize;\n"
           "uniform vec3 uMap;\n"
           "out vec4 finalColor;\n"
           "void main() {\n"
           "  int bx = int(floor(vSample.x + 0.5));\n"
           "  int by = int(floor(vSample.y + 0.5));\n"
           "  int lo = vSample.z > 0.5 ? 0 : 1;\n"
           "  int hi = vSample.z > 0.5 ? 4 : 3;\n"
           "  float dThr = vSample.w;\n"
           "  int cnt = 0, sumC = 0, sumR = 0;\n"
           "  for (int r = lo; r < hi; ++r) {\n"
           "    for (int c = lo; c < hi; ++c) {\n"
           "      int px = clamp(int(uMap.x + (float(bx + c) + 0.5) * uMap.y), 0, uFbSize.x - 1);\n"
           "      int py = clamp(int((float(by + r) + 0.5) * uMap.z), 0, uFbSize.y - 1);\n"
           "      float d = texelFetch(uDepthTex, ivec2(px, uFbSize.y - 1 - py), 0).r;\n"
           "      if (d >= 1.0 || d > dThr) { cnt += 1; sumC += c; sumR += r; }\n"
           "    }\n"
           "  }\n"
           "  int num = cnt * 2;\n"
           "  int debId = int(floor(vDebId + 0.5));\n"
           "  if (debId > 0) {\n"
           "    int prevCnt = int(floor(texelFetch(uDebounceTex, ivec2(debId, 0), 0).r * 255.0 + 0.5));\n"
           "    num = prevCnt + cnt;\n"
           "  }\n"
           "  finalColor = vec4(float(cnt), float(sumC), float(sumR), float(num)) / 255.0;\n"
           "}\n";
}

inline const char *debVertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec2 aPos;\n"
           "layout(location = 1) in float aIdx;\n"
           "flat out float vIdx;\n"
           "void main() {\n"
           "  vIdx = aIdx;\n"
           "  gl_Position = vec4(aPos, 0.0, 1.0);\n"
           "}\n";
}

inline const char *debFragmentShader() {
    return "#version 330\n"
           "flat in float vIdx;\n"
           "uniform sampler2D uOccTex;\n"
           "out vec4 finalColor;\n"
           "void main() {\n"
           "  int idx = int(floor(vIdx + 0.5));\n"
           "  float rawCnt = texelFetch(uOccTex, ivec2(idx, 0), 0).r;\n"
           "  finalColor = vec4(rawCnt, 0.0, 0.0, 1.0);\n"
           "}\n";
}

inline const char *sprVertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec2 aCorner;\n"
           "layout(location = 1) in vec4 aData0;\n"   // occIdx, baseX, baseY, intensity
           "layout(location = 2) in vec4 aData1;\n"   // q2Dir, qDir, inf, minBright
           "layout(location = 3) in vec4 aRgb;\n"     // fl.rgb, pad
           "uniform sampler2D uOccTex;\n"
           "uniform vec4 uScreen;\n"                  // fbw, fbh, x0, ox
           "uniform vec4 uScale;\n"                   // sx, sy, oy, 0
           "uniform vec4 uCenter;\n"                  // cx, cy, 0, 0
           "uniform vec4 uSprGeom;\n"                 // t, half, isLayerGt0, cap
           "uniform vec4 uSprUv;\n"                   // u0, v0, u1, v1
           "uniform vec4 uSprRgba;\n"                 // s.rgba
           "out vec2 fragTexCoord;\n"
           "out vec4 fragColor;\n"
           "void main() {\n"
           "  int idx = int(floor(aData0.x + 0.5));\n"
           "  vec4 occ = floor(texelFetch(uOccTex, ivec2(idx, 0), 0) * 255.0 + 0.5);\n"
           "  float cnt = occ.r;\n"
           "  float sumC = occ.g;\n"
           "  float sumR = occ.b;\n"
           "  float num = occ.a;\n"
           "  float denom = aData1.z > 0.5 ? 32.0 : 8.0;\n"
           "  float frac = num / denom;\n"
           "  float I = aData0.w * frac;\n"
           "  float bright = I * aData1.x;\n"
           "  float sz = sqrt(max(I, 0.0)) * aData1.y;\n"
           "  if (cnt < 0.5 || I < (1.0 / 256.0) || (uSprGeom.z > 0.5 && bright < aData1.w)) {\n"
           "    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);\n"
           "    fragTexCoord = vec2(0.0);\n"
           "    fragColor = vec4(0.0);\n"
           "    return;\n"
           "  }\n"
           "  float off = aData1.z > 0.5 ? 2.0 : 1.0;\n"
           "  float shift = 1.5 - off;\n"
           "  float fx = aData0.y - shift + (sumC / cnt - off);\n"
           "  float fy = aData0.z - shift + (sumR / cnt - off);\n"
           "  float px = uCenter.x + uSprGeom.x * (fx - uCenter.x);\n"
           "  float py = uCenter.y + uSprGeom.x * (fy - uCenter.y);\n"
           "  float h = uSprGeom.z < 0.5 ? (uSprGeom.y * sz * uSprRgba.a) : uSprGeom.y;\n"
           "  float xa = trunc((px + h) * 16.0) / 16.0;\n"
           "  float ya = trunc((py + 0.5 * h) * 16.0) / 16.0;\n"
           "  float xb = trunc((px - h) * 16.0) / 16.0;\n"
           "  float yb = trunc((py - 0.5 * h) * 16.0) / 16.0;\n"
           "  float sxA = uScreen.z + (xa - uScreen.w) * uScale.x;\n"
           "  float syA = (ya - uScale.z) * uScale.y;\n"
           "  float sxB = uScreen.z + (xb - uScreen.w) * uScale.x;\n"
           "  float syB = (yb - uScale.z) * uScale.y;\n"
           "  float outX = mix(sxA, sxB, aCorner.x);\n"
           "  float outY = mix(syA, syB, aCorner.y);\n"
           "  vec3 col = uSprRgba.rgb * aRgb.rgb;\n"
           "  if (uSprGeom.z > 0.5) col *= uSprRgba.a * bright;\n"
           "  col = floor(clamp(col, 0.0, uSprGeom.w));\n"
           "  fragColor = vec4(col / 255.0, 128.0 / 255.0);\n"
           "  fragTexCoord = vec2(mix(uSprUv.x, uSprUv.z, aCorner.x), mix(uSprUv.y, uSprUv.w, aCorner.y));\n"
           "  gl_Position = vec4((outX / uScreen.x) * 2.0 - 1.0, 1.0 - (outY / uScreen.y) * 2.0, 0.0, 1.0);\n"
           "}\n";
}

inline const char *sprFragmentShader() {
    return "#version 330\n"
           "in vec2 fragTexCoord;\n"
           "in vec4 fragColor;\n"
           "uniform sampler2D uTex;\n"
           "uniform float uAlphaRef;\n"
           "uniform float uGsTrunc;\n"
           "out vec4 finalColor;\n"
           "void main() {\n"
           "  vec4 tx = texture(uTex, fragTexCoord);\n"
           "  vec4 t = tx * fragColor;\n"
           "  float as = t.a;\n"
           "  if (uGsTrunc > 0.5) {\n"
           "    vec4 txi = floor(tx * 255.0 + 0.5);\n"
           "    vec4 cvi = floor(fragColor * 255.0 + 0.001);\n"
           "    t.rgb = min(floor(txi.rgb * cvi.rgb / 128.0), 255.0) / 255.0;\n"
           "    as = min(floor(txi.a * cvi.a / 128.0), 255.0) / 128.0;\n"
           "  } else {\n"
           "    t.rgb = min(t.rgb * 1.9922, vec3(1.0));\n"
           "    as = min(t.a * 3.9690, 1.9922);\n"
           "  }\n"
           "  if (as * 128.0 <= uAlphaRef) discard;\n"
           "  finalColor = vec4(t.rgb * as, 1.0);\n"
           "}\n";
}

}  // namespace wotm::flaregpu

#ifdef RAYLIB_H
#include "rlgl.h"
#include "wotm_glsl.hpp"

extern "C" {
extern void (*glad_glGenTextures)(int, unsigned *);
extern void (*glad_glDeleteTextures)(int, const unsigned *);
extern void (*glad_glTexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
extern void (*glad_glTexParameteri)(unsigned, unsigned, int);
extern void (*glad_glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
extern void (*glad_glGetFramebufferAttachmentParameteriv)(unsigned, unsigned, unsigned, int *);
extern void (*glad_glGetRenderbufferParameteriv)(unsigned, unsigned, int *);
extern void (*glad_glGetIntegerv)(unsigned, int *);
extern unsigned (*glad_glCheckFramebufferStatus)(unsigned);
extern void (*glad_glGenFramebuffers)(int, unsigned *);
extern void (*glad_glDeleteFramebuffers)(int, const unsigned *);
extern void (*glad_glBindFramebuffer)(unsigned, unsigned);
extern void (*glad_glBindRenderbuffer)(unsigned, unsigned);
extern void (*glad_glBlitFramebuffer)(int, int, int, int, int, int, int, int, unsigned, unsigned);
extern void (*glad_glDrawBuffer)(unsigned);
extern void (*glad_glReadBuffer)(unsigned);
extern void (*glad_glGenVertexArrays)(int, unsigned *);
extern void (*glad_glDeleteVertexArrays)(int, const unsigned *);
extern void (*glad_glBindVertexArray)(unsigned);
extern void (*glad_glGenBuffers)(int, unsigned *);
extern void (*glad_glDeleteBuffers)(int, const unsigned *);
extern void (*glad_glBindBuffer)(unsigned, unsigned);
extern void (*glad_glBufferData)(unsigned, ptrdiff_t, const void *, unsigned);
extern void (*glad_glBufferSubData)(unsigned, ptrdiff_t, ptrdiff_t, const void *);
extern void (*glad_glVertexAttribPointer)(unsigned, int, unsigned, unsigned char, int, const void *);
extern void (*glad_glVertexAttribDivisor)(unsigned, unsigned);
extern void (*glad_glEnableVertexAttribArray)(unsigned);
extern void (*glad_glUseProgram)(unsigned);
extern void (*glad_glUniform1f)(int, float);
extern void (*glad_glUniform1i)(int, int);
extern void (*glad_glUniform2i)(int, int, int);
extern void (*glad_glUniform3f)(int, float, float, float);
extern void (*glad_glUniform4f)(int, float, float, float, float);
extern void (*glad_glActiveTexture)(unsigned);
extern void (*glad_glBindTexture)(unsigned, unsigned);
extern void (*glad_glDrawArrays)(unsigned, int, int);
extern void (*glad_glDrawArraysInstanced)(unsigned, int, int, int);
extern void (*glad_glClearColor)(float, float, float, float);
extern void (*glad_glClear)(unsigned);
extern void (*glad_glViewport)(int, int, int, int);
}

namespace wotm::flaregpu {

class FlareGpu {
public:
    static constexpr int kMaxFlares = 128;
    static constexpr int kDebounceSize = 2048;

    FlareGpu() = default;
    FlareGpu(const FlareGpu &) = delete;
    FlareGpu &operator=(const FlareGpu &) = delete;

    void resetDebounce() { debounceDirty_ = true; }

    // Releases all GL objects while a GL context is active (also called on partial init failure or context reset).
    void release() {
        const unsigned defId = rlGetShaderIdDefault();
        if (IsShaderValid(occSh_) && occSh_.id != defId) UnloadShader(occSh_);
        if (IsShaderValid(debSh_) && debSh_.id != defId) UnloadShader(debSh_);
        if (IsShaderValid(sprSh_) && sprSh_.id != defId) UnloadShader(sprSh_);
        occSh_ = {}; debSh_ = {}; sprSh_ = {};
        if (glad_glDeleteTextures) {
            if (depthTex_) glad_glDeleteTextures(1, &depthTex_);
            if (occTex_) glad_glDeleteTextures(1, &occTex_);
            if (debTex_) glad_glDeleteTextures(1, &debTex_);
        }
        if (glad_glDeleteFramebuffers) {
            if (depthFbo_) glad_glDeleteFramebuffers(1, &depthFbo_);
            if (occFbo_) glad_glDeleteFramebuffers(1, &occFbo_);
            if (debFbo_) glad_glDeleteFramebuffers(1, &debFbo_);
        }
        if (glad_glDeleteBuffers) {
            if (occVbo_) glad_glDeleteBuffers(1, &occVbo_);
            if (debVbo_) glad_glDeleteBuffers(1, &debVbo_);
            if (quadVbo_) glad_glDeleteBuffers(1, &quadVbo_);
            if (sprInstVbo_) glad_glDeleteBuffers(1, &sprInstVbo_);
        }
        if (glad_glDeleteVertexArrays) {
            if (occVao_) glad_glDeleteVertexArrays(1, &occVao_);
            if (debVao_) glad_glDeleteVertexArrays(1, &debVao_);
            if (sprVao_) glad_glDeleteVertexArrays(1, &sprVao_);
        }
        depthFbo_ = depthTex_ = depthIntFmt_ = 0;
        depthW_ = depthH_ = 0;
        cachedFmtFbo_ = cachedRbFmt_ = 0;
        cachedFmtW_ = cachedFmtH_ = cachedRbDepthBits_ = 0;
        occFbo_ = occTex_ = debFbo_ = debTex_ = 0;
        occVao_ = occVbo_ = debVao_ = debVbo_ = 0;
        sprVao_ = quadVbo_ = sprInstVbo_ = 0;
        tried_ = ok_ = loggedDraw_ = false;
        debounceDirty_ = true;
    }

    bool ready() {
        if (tried_) return ok_;
        tried_ = true;
        if (!glad_glGenTextures || !glad_glDeleteTextures || !glad_glTexImage2D || !glad_glTexParameteri ||
            !glad_glFramebufferTexture2D || !glad_glGetFramebufferAttachmentParameteriv || !glad_glGetRenderbufferParameteriv ||
            !glad_glGetIntegerv || !glad_glCheckFramebufferStatus || !glad_glGenFramebuffers || !glad_glBindFramebuffer ||
            !glad_glBindRenderbuffer || !glad_glBlitFramebuffer || !glad_glGenVertexArrays || !glad_glBindVertexArray ||
            !glad_glGenBuffers || !glad_glBindBuffer || !glad_glBufferData || !glad_glBufferSubData ||
            !glad_glVertexAttribPointer || !glad_glVertexAttribDivisor || !glad_glEnableVertexAttribArray ||
            !glad_glUseProgram || !glad_glUniform1f || !glad_glUniform1i || !glad_glUniform2i || !glad_glUniform3f ||
            !glad_glUniform4f || !glad_glActiveTexture || !glad_glBindTexture || !glad_glDrawArrays ||
            !glad_glDrawArraysInstanced || !glad_glClearColor || !glad_glClear || !glad_glViewport) {
            return ok_ = false;
        }

        occSh_ = LoadShaderFromMemory(wotm_glsl::forTarget(occVertexShader(), WOTM_GLSL_ES).c_str(),
                                      wotm_glsl::forTarget(occFragmentShader(), WOTM_GLSL_ES).c_str());
        debSh_ = LoadShaderFromMemory(wotm_glsl::forTarget(debVertexShader(), WOTM_GLSL_ES).c_str(),
                                      wotm_glsl::forTarget(debFragmentShader(), WOTM_GLSL_ES).c_str());
        sprSh_ = LoadShaderFromMemory(wotm_glsl::forTarget(sprVertexShader(), WOTM_GLSL_ES).c_str(),
                                      wotm_glsl::forTarget(sprFragmentShader(), WOTM_GLSL_ES).c_str());
        const unsigned defId = rlGetShaderIdDefault();
        if (!IsShaderValid(occSh_) || occSh_.id == defId || !IsShaderValid(debSh_) || debSh_.id == defId ||
            !IsShaderValid(sprSh_) || sprSh_.id == defId) {
            std::fprintf(stderr, "[flare] GPU flare shaders failed to compile\n");
            release();
            tried_ = true;
            return ok_ = false;
        }

        occDepthLoc_ = GetShaderLocation(occSh_, "uDepthTex");
        occDebLoc_ = GetShaderLocation(occSh_, "uDebounceTex");
        occFbLoc_ = GetShaderLocation(occSh_, "uFbSize");
        occMapLoc_ = GetShaderLocation(occSh_, "uMap");
        debOccLoc_ = GetShaderLocation(debSh_, "uOccTex");
        sprOccLoc_ = GetShaderLocation(sprSh_, "uOccTex");
        sprTexLoc_ = GetShaderLocation(sprSh_, "uTex");
        sprScreenLoc_ = GetShaderLocation(sprSh_, "uScreen");
        sprScaleLoc_ = GetShaderLocation(sprSh_, "uScale");
        sprCenterLoc_ = GetShaderLocation(sprSh_, "uCenter");
        sprGeomLoc_ = GetShaderLocation(sprSh_, "uSprGeom");
        sprUvLoc_ = GetShaderLocation(sprSh_, "uSprUv");
        sprRgbaLoc_ = GetShaderLocation(sprSh_, "uSprRgba");
        sprAlphaRefLoc_ = GetShaderLocation(sprSh_, "uAlphaRef");
        sprGsTruncLoc_ = GetShaderLocation(sprSh_, "uGsTrunc");

        // Save current FBO/viewport while setting up offscreen textures.
        int prevFbo = 0;
        glad_glGetIntegerv(kDrawFbBinding, &prevFbo);

        if (!makeRgbaTarget(occFbo_, occTex_, kMaxFlares, 1) || !makeRgbaTarget(debFbo_, debTex_, kDebounceSize, 1)) {
            glad_glBindFramebuffer(kFramebuffer, unsigned(prevFbo));
            release();
            tried_ = true;
            return ok_ = false;
        }
        glad_glBindFramebuffer(kFramebuffer, unsigned(prevFbo));

        // Occlusion pass VAO/VBO (layout: x, y, bx, by, inf, dThr, debId = 7 floats)
        glad_glGenVertexArrays(1, &occVao_);
        glad_glGenBuffers(1, &occVbo_);
        glad_glBindVertexArray(occVao_);
        glad_glBindBuffer(kArrayBuffer, occVbo_);
        glad_glEnableVertexAttribArray(0);
        glad_glVertexAttribPointer(0, 2, kFloat, 0, sizeof(OccVert), reinterpret_cast<const void *>(offsetof(OccVert, x)));
        glad_glEnableVertexAttribArray(1);
        glad_glVertexAttribPointer(1, 4, kFloat, 0, sizeof(OccVert), reinterpret_cast<const void *>(offsetof(OccVert, bx)));
        glad_glEnableVertexAttribArray(2);
        glad_glVertexAttribPointer(2, 1, kFloat, 0, sizeof(OccVert), reinterpret_cast<const void *>(offsetof(OccVert, debId)));

        // Debounce pass VAO/VBO (layout: x, y, idx = 3 floats)
        glad_glGenVertexArrays(1, &debVao_);
        glad_glGenBuffers(1, &debVbo_);
        glad_glBindVertexArray(debVao_);
        glad_glBindBuffer(kArrayBuffer, debVbo_);
        glad_glEnableVertexAttribArray(0);
        glad_glVertexAttribPointer(0, 2, kFloat, 0, sizeof(DebVert), reinterpret_cast<const void *>(offsetof(DebVert, x)));
        glad_glEnableVertexAttribArray(1);
        glad_glVertexAttribPointer(1, 1, kFloat, 0, sizeof(DebVert), reinterpret_cast<const void *>(offsetof(DebVert, idx)));

        // Sprite pass VAO + static unit quad VBO + dynamic per-instance VBO
        static const float kQuad[12] = {0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f};
        glad_glGenVertexArrays(1, &sprVao_);
        glad_glGenBuffers(1, &quadVbo_);
        glad_glGenBuffers(1, &sprInstVbo_);
        glad_glBindVertexArray(sprVao_);
        glad_glBindBuffer(kArrayBuffer, quadVbo_);
        glad_glBufferData(kArrayBuffer, sizeof(kQuad), kQuad, kStaticDraw);
        glad_glEnableVertexAttribArray(0);
        glad_glVertexAttribPointer(0, 2, kFloat, 0, 2 * sizeof(float), nullptr);
        glad_glVertexAttribDivisor(0, 0);
        glad_glBindBuffer(kArrayBuffer, sprInstVbo_);
        glad_glEnableVertexAttribArray(1);
        glad_glEnableVertexAttribArray(2);
        glad_glEnableVertexAttribArray(3);
        glad_glVertexAttribDivisor(1, 1);
        glad_glVertexAttribDivisor(2, 1);
        glad_glVertexAttribDivisor(3, 1);
        glad_glBindBuffer(kArrayBuffer, 0);
        glad_glBindVertexArray(0);

        gsTrunc_ = (std::getenv("WOTM_GSTRUNC") && std::atoi(std::getenv("WOTM_GSTRUNC")) == 0) ? 0.f : 1.f;
        return ok_ = true;
    }

    // Draws all flares in `f` using GPU depth-texture occlusion. Returns false if GPU init failed or depth blit cannot
    // run on the currently bound framebuffer (caller falls back to CPU glReadPixels on desktop, or skips in WebGL2).
    // Passing knownDrawFbo avoids per-frame glGet* queries (which are synchronous IPC stalls in WebGL2 browsers).
    template <class FlareFrameT, class TexFn, class BlobFn>
    bool draw(const FlareFrameT &f, int fbw, int fbh, float x0, float sx, float sy, double zn, double zf,
              float alphaRef, const TexFn &texture, const BlobFn &blobTex, void (*beforeDepthRead)(),
              bool (*depthReadIsMsaa)() = nullptr, unsigned knownDrawFbo = 0,
              unsigned dstColorFboOverride = 0, bool hasDstOverride = false) {
        (void)beforeDepthRead;
        if (f.e.empty() || f.nspr <= 0 || fbw <= 0 || fbh <= 0) return true;
        if (!ready()) return false;

        int origDrawFbo = int(knownDrawFbo);
        int origVp[4] = {0, 0, fbw, fbh};
        if (knownDrawFbo == 0) {
            glad_glGetIntegerv(kDrawFbBinding, &origDrawFbo);
            glad_glGetIntegerv(kViewport, origVp);
        }

        // Prepare per-entry data on CPU (zero GL reads; no cap on flare count, chunked in slices of kMaxFlares).
        preps_.clear();
        for (const auto &fl : f.e) {
            PrepEntry pe;
            if (prepareEntry(fl, f.cx, f.cy, f.vw, f.vh, f.zScale, f.zOff, zn, zf, f.spr, f.nspr, pe))
                preps_.push_back(pe);
        }
        if (preps_.empty()) return true;

        // Blit the source framebuffer's depth directly into depthTex_ (single blit for both non-MSAA and MSAA
        // FBOs; GL_DEPTH_BUFFER_BIT + GL_NEAREST resolves multisample GL_DEPTH_COMPONENT24 directly into the
        // matching single-sample depth texture with zero per-frame glGet* queries).
        const bool msaa = depthReadIsMsaa && depthReadIsMsaa();
        const int srcReadFbo = origDrawFbo;
        if (srcReadFbo == 0) {
            glad_glBindFramebuffer(kFramebuffer, unsigned(origDrawFbo));
            return false;   // default window framebuffer: desktop fallback handles direct glReadPixels
        }

        unsigned rbFmt = kDepth24;
        int rbDepthBits = 0;
        if (!msaa) {
            if (cachedFmtFbo_ == unsigned(srcReadFbo) && cachedFmtW_ == fbw && cachedFmtH_ == fbh) {
                rbFmt = cachedRbFmt_;
                rbDepthBits = cachedRbDepthBits_;
            } else {
                glad_glBindFramebuffer(kReadFb, unsigned(srcReadFbo));
                int attType = 0, attName = 0;
                glad_glGetFramebufferAttachmentParameteriv(kReadFb, kDepthAtt, kAttObjType, &attType);
                glad_glGetFramebufferAttachmentParameteriv(kReadFb, kDepthAtt, kAttObjName, &attName);
                if (attType == int(kRenderbuffer) && attName > 0) {
                    int prevRb = 0, fmt = 0;
                    glad_glGetIntegerv(kRbBinding, &prevRb);
                    glad_glBindRenderbuffer(kRenderbuffer, unsigned(attName));
                    glad_glGetRenderbufferParameteriv(kRenderbuffer, kRbInternalFmt, &fmt);
                    if (fmt == int(kDepthComp))
                        glad_glGetRenderbufferParameteriv(kRenderbuffer, kRbDepthSize, &rbDepthBits);
                    glad_glBindRenderbuffer(kRenderbuffer, unsigned(prevRb));
                    if (fmt > 0) rbFmt = unsigned(fmt);
                }
                cachedFmtFbo_ = unsigned(srcReadFbo);
                cachedFmtW_ = fbw;
                cachedFmtH_ = fbh;
                cachedRbFmt_ = rbFmt;
                cachedRbDepthBits_ = rbDepthBits;
            }
        }
        const DepthTexFmt df = depthTexFormat(rbFmt, rbDepthBits);
        if (!ensureDepthTarget(fbw, fbh, df)) {
            glad_glBindFramebuffer(kFramebuffer, unsigned(origDrawFbo));
            return false;
        }

        glad_glBindFramebuffer(kReadFb, unsigned(srcReadFbo));
        glad_glBindFramebuffer(kDrawFb, depthFbo_);
        glad_glBlitFramebuffer(0, 0, fbw, fbh, 0, 0, fbw, fbh, kDepthBit, kNearest);

        // Pass 0 (lazy): clear debounce texture on stage/match reset.
        if (debounceDirty_) {
            debounceDirty_ = false;
            glad_glBindFramebuffer(kFramebuffer, debFbo_);
            glad_glViewport(0, 0, kDebounceSize, 1);
            glad_glClearColor(0.f, 0.f, 0.f, 0.f);
            glad_glClear(kColorBit);
        }

        const unsigned dstFbo = hasDstOverride ? dstColorFboOverride : unsigned(origDrawFbo);
        const float ox = f.cx - 0.5f * f.vw, oy = f.cy - 0.5f * f.vh;

        // Process in chunks of kMaxFlares (usually 1 chunk; additive sprite blend is commutative across chunks).
        for (size_t chunk0 = 0; chunk0 < preps_.size(); chunk0 += size_t(kMaxFlares)) {
            const int chunkN = int(chunkLen(preps_.size(), chunk0, size_t(kMaxFlares)));

            // Pass 1: compute 16/4-sample visibility, centroid sums, and debounced numerator into occTex_.
            occVerts_.clear();
            debVerts_.clear();
            for (int i = 0; i < chunkN; ++i) {
                const PrepEntry &p = preps_[chunk0 + size_t(i)];
                const float xL = (float(i) / float(kMaxFlares)) * 2.f - 1.f;
                const float xR = (float(i + 1) / float(kMaxFlares)) * 2.f - 1.f;
                const float fx = float(p.bx), fy = float(p.by), fi = p.inf ? 1.f : 0.f, fd = float(p.debId);
                occVerts_.push_back({xL, -1.f, fx, fy, fi, p.dThr, fd});
                occVerts_.push_back({xR, -1.f, fx, fy, fi, p.dThr, fd});
                occVerts_.push_back({xR,  1.f, fx, fy, fi, p.dThr, fd});
                occVerts_.push_back({xL, -1.f, fx, fy, fi, p.dThr, fd});
                occVerts_.push_back({xR,  1.f, fx, fy, fi, p.dThr, fd});
                occVerts_.push_back({xL,  1.f, fx, fy, fi, p.dThr, fd});
                if (p.debId > 0) {
                    const float dL = (float(p.debId) / float(kDebounceSize)) * 2.f - 1.f;
                    const float dR = (float(p.debId + 1) / float(kDebounceSize)) * 2.f - 1.f;
                    const float fidx = float(i);
                    debVerts_.push_back({dL, -1.f, fidx});
                    debVerts_.push_back({dR, -1.f, fidx});
                    debVerts_.push_back({dR,  1.f, fidx});
                    debVerts_.push_back({dL, -1.f, fidx});
                    debVerts_.push_back({dR,  1.f, fidx});
                    debVerts_.push_back({dL,  1.f, fidx});
                }
            }

            rlDisableDepthTest();
            rlDisableBackfaceCulling();
            rlDisableColorBlend();

            glad_glBindFramebuffer(kFramebuffer, occFbo_);
            glad_glViewport(0, 0, kMaxFlares, 1);
            glad_glUseProgram(occSh_.id);
            glad_glActiveTexture(kTexture0);
            glad_glBindTexture(kTexture2D, depthTex_);
            glad_glUniform1i(occDepthLoc_, 0);
            glad_glActiveTexture(kTexture1);
            glad_glBindTexture(kTexture2D, debTex_);
            glad_glUniform1i(occDebLoc_, 1);
            glad_glUniform2i(occFbLoc_, fbw, fbh);
            glad_glUniform3f(occMapLoc_, x0, sx, sy);
            glad_glBindVertexArray(occVao_);
            glad_glBindBuffer(kArrayBuffer, occVbo_);
            glad_glBufferData(kArrayBuffer, ptrdiff_t(occVerts_.size() * sizeof(OccVert)), nullptr, kStreamDraw);
            glad_glBufferSubData(kArrayBuffer, 0, ptrdiff_t(occVerts_.size() * sizeof(OccVert)), occVerts_.data());
            glad_glDrawArrays(kTriangles, 0, int(occVerts_.size()));

            // Pass 2: update debounce texture for entries with 0 < id < 0x7FF.
            if (!debVerts_.empty()) {
                glad_glBindFramebuffer(kFramebuffer, debFbo_);
                glad_glViewport(0, 0, kDebounceSize, 1);
                glad_glUseProgram(debSh_.id);
                glad_glActiveTexture(kTexture0);
                glad_glBindTexture(kTexture2D, occTex_);
                glad_glUniform1i(debOccLoc_, 0);
                glad_glBindVertexArray(debVao_);
                glad_glBindBuffer(kArrayBuffer, debVbo_);
                glad_glBufferData(kArrayBuffer, ptrdiff_t(debVerts_.size() * sizeof(DebVert)), nullptr, kStreamDraw);
                glad_glBufferSubData(kArrayBuffer, 0, ptrdiff_t(debVerts_.size() * sizeof(DebVert)), debVerts_.data());
                glad_glDrawArrays(kTriangles, 0, int(debVerts_.size()));
            }

            // Build per-layer instance slices on CPU (all layers concatenated into one single VBO upload).
            sprInsts_.clear();
            layerRuns_.clear();
            for (int k = 0; k < f.nspr; ++k) {
                const int first = int(sprInsts_.size());
                for (int i = 0; i < chunkN; ++i) {
                    const PrepEntry &p = preps_[chunk0 + size_t(i)];
                    if (!p.drawOn || !std::isfinite(p.minBright[k])) continue;
                    sprInsts_.push_back({float(i), p.x, p.y, p.intensity, p.q2Dir, p.qDir, p.inf ? 1.f : 0.f, p.minBright[k],
                                         p.rgb[0], p.rgb[1], p.rgb[2], 0.f});
                }
                const int count = int(sprInsts_.size()) - first;
                if (count > 0) layerRuns_.push_back({k, first, count});
            }

            // Pass 3: draw flare sprites into the target framebuffer using instanced draws.
            glad_glBindFramebuffer(kFramebuffer, dstFbo);
            glad_glViewport(origVp[0], origVp[1], origVp[2], origVp[3]);

            if (!layerRuns_.empty()) {
                rlEnableColorBlend();
                rlSetBlendFactors(RL_ONE, RL_ONE, RL_FUNC_ADD);
                rlSetBlendMode(RL_BLEND_CUSTOM);

                glad_glUseProgram(sprSh_.id);
                glad_glActiveTexture(kTexture1);
                glad_glBindTexture(kTexture2D, occTex_);
                glad_glUniform1i(sprOccLoc_, 1);
                glad_glActiveTexture(kTexture0);
                glad_glUniform1i(sprTexLoc_, 0);
                glad_glUniform4f(sprScreenLoc_, float(fbw), float(fbh), x0, ox);
                glad_glUniform4f(sprScaleLoc_, sx, sy, oy, 0.f);
                glad_glUniform4f(sprCenterLoc_, f.cx, f.cy, 0.f, 0.f);
                glad_glUniform1f(sprAlphaRefLoc_, alphaRef);
                glad_glUniform1f(sprGsTruncLoc_, gsTrunc_);

                glad_glBindVertexArray(sprVao_);
                glad_glBindBuffer(kArrayBuffer, sprInstVbo_);
                glad_glBufferData(kArrayBuffer, ptrdiff_t(sprInsts_.size() * sizeof(SprInst)), nullptr, kStreamDraw);
                glad_glBufferSubData(kArrayBuffer, 0, ptrdiff_t(sprInsts_.size() * sizeof(SprInst)), sprInsts_.data());

                for (const LayerRun &run : layerRuns_) {
                    const auto &s = f.spr[run.k];
                    unsigned tex = s.texId ? texture(s.texId, s.tex0) : 0;
                    if (!tex) tex = blobTex();
                    const float tw = float(1u << ((s.tex0 >> 26) & 15));
                    const float th = float(1u << ((s.tex0 >> 30) & 15));
                    const float cap = run.k == 0 ? 255.f : 32.f;
                    glad_glBindTexture(kTexture2D, tex);
                    glad_glUniform4f(sprGeomLoc_, s.t, s.half, run.k == 0 ? 0.f : 1.f, cap);
                    glad_glUniform4f(sprUvLoc_, 0.5f / tw, 0.5f / th, s.uvMax / tw, s.uvMax / th);
                    glad_glUniform4f(sprRgbaLoc_, s.rgba[0], s.rgba[1], s.rgba[2], s.rgba[3]);
                    const size_t base = size_t(run.first) * sizeof(SprInst);
                    glad_glVertexAttribPointer(1, 4, kFloat, 0, sizeof(SprInst), reinterpret_cast<const void *>(base + offsetof(SprInst, occIdx)));
                    glad_glVertexAttribPointer(2, 4, kFloat, 0, sizeof(SprInst), reinterpret_cast<const void *>(base + offsetof(SprInst, q2Dir)));
                    glad_glVertexAttribPointer(3, 4, kFloat, 0, sizeof(SprInst), reinterpret_cast<const void *>(base + offsetof(SprInst, r)));
                    glad_glDrawArraysInstanced(kTriangles, 0, 6, run.count);
                }
            } else {
                rlEnableColorBlend();
            }
        }

        // Restore GL state cleanly for whatever draws next (HUD, etc.).
        glad_glActiveTexture(kTexture1);
        glad_glBindTexture(kTexture2D, 0);
        glad_glActiveTexture(kTexture0);
        glad_glBindTexture(kTexture2D, 0);
        glad_glBindBuffer(kArrayBuffer, 0);
        glad_glBindVertexArray(0);
        glad_glUseProgram(0);
        glad_glBindFramebuffer(kFramebuffer, unsigned(origDrawFbo));
        glad_glViewport(origVp[0], origVp[1], origVp[2], origVp[3]);
        rlEnableBackfaceCulling();
        rlEnableDepthTest();
        if (!loggedDraw_) {
            loggedDraw_ = true;
            std::fprintf(stderr, "[flare] gpu active (%dx%d fmt 0x%x msaa=%d entries=%zu)\n",
                         fbw, fbh, df.internalFmt, msaa ? 1 : 0, preps_.size());
        }
        return true;
    }

private:
    struct OccVert { float x, y, bx, by, inf, dThr, debId; };
    struct DebVert { float x, y, idx; };
    struct SprInst { float occIdx, baseX, baseY, intensity, q2Dir, qDir, inf, minBright, r, g, b, pad; };
    static_assert(sizeof(SprInst) == 48, "4-byte aligned per-instance layout");
    struct LayerRun { int k, first, count; };

    static constexpr unsigned kArrayBuffer = 0x8892, kStaticDraw = 0x88E4, kStreamDraw = 0x88E0;
    static constexpr unsigned kTexture2D = 0x0DE1, kTexture0 = 0x84C0, kTexture1 = 0x84C1;
    static constexpr unsigned kFloat = 0x1406, kUByte = 0x1401, kTriangles = 0x0004;
    static constexpr unsigned kRgba = 0x1908, kRgba8 = 0x8058;
    static constexpr unsigned kNearest = 0x2600, kClampEdge = 0x812F;
    static constexpr unsigned kTexMinFilter = 0x2801, kTexMagFilter = 0x2800, kTexWrapS = 0x2802, kTexWrapT = 0x2803;
    static constexpr unsigned kFramebuffer = 0x8D40, kReadFb = 0x8CA8, kDrawFb = 0x8CA9;
    static constexpr unsigned kDrawFbBinding = 0x8CA6, kReadFbBinding = 0x8CAA, kViewport = 0x0BA2;
    static constexpr unsigned kRenderbuffer = 0x8D41, kRbBinding = 0x8CA7, kRbInternalFmt = 0x8D44, kRbDepthSize = 0x8D54;
    static constexpr unsigned kColor0 = 0x8CE0, kDepthAtt = 0x8D00, kDepthComp = 0x1902, kDepth24 = 0x81A6;
    static constexpr unsigned kAttObjType = 0x8CD0, kAttObjName = 0x8CD1;
    static constexpr unsigned kColorBit = 0x4000, kDepthBit = 0x100, kComplete = 0x8CD5;

    bool makeRgbaTarget(unsigned &fbo, unsigned &tex, int w, int h) {
        glad_glGenTextures(1, &tex);
        glad_glBindTexture(kTexture2D, tex);
        glad_glTexImage2D(kTexture2D, 0, int(kRgba8), w, h, 0, kRgba, kUByte, nullptr);
        glad_glTexParameteri(kTexture2D, kTexMinFilter, int(kNearest));
        glad_glTexParameteri(kTexture2D, kTexMagFilter, int(kNearest));
        glad_glTexParameteri(kTexture2D, kTexWrapS, int(kClampEdge));
        glad_glTexParameteri(kTexture2D, kTexWrapT, int(kClampEdge));
        glad_glBindTexture(kTexture2D, 0);

        glad_glGenFramebuffers(1, &fbo);
        glad_glBindFramebuffer(kFramebuffer, fbo);
        glad_glFramebufferTexture2D(kFramebuffer, kColor0, kTexture2D, tex, 0);
        return glad_glCheckFramebufferStatus(kFramebuffer) == kComplete;
    }

    bool ensureDepthTarget(int w, int h, const DepthTexFmt &df) {
        if (depthFbo_ && depthTex_ && depthW_ == w && depthH_ == h && depthIntFmt_ == df.internalFmt) return true;
        if (depthTex_) { glad_glDeleteTextures(1, &depthTex_); depthTex_ = 0; }
        if (!depthFbo_) glad_glGenFramebuffers(1, &depthFbo_);
        glad_glGenTextures(1, &depthTex_);
        glad_glBindTexture(kTexture2D, depthTex_);
        glad_glTexImage2D(kTexture2D, 0, int(df.internalFmt), w, h, 0, df.format, df.type, nullptr);
        glad_glTexParameteri(kTexture2D, kTexMinFilter, int(kNearest));
        glad_glTexParameteri(kTexture2D, kTexMagFilter, int(kNearest));
        glad_glTexParameteri(kTexture2D, kTexWrapS, int(kClampEdge));
        glad_glTexParameteri(kTexture2D, kTexWrapT, int(kClampEdge));
        glad_glBindTexture(kTexture2D, 0);

        glad_glBindFramebuffer(kFramebuffer, depthFbo_);
        glad_glFramebufferTexture2D(kFramebuffer, df.attachment, kTexture2D, depthTex_, 0);
        if (glad_glDrawBuffer) glad_glDrawBuffer(0);
        if (glad_glReadBuffer) glad_glReadBuffer(0);
        const bool ok = glad_glCheckFramebufferStatus(kFramebuffer) == kComplete;
        depthW_ = w;
        depthH_ = h;
        depthIntFmt_ = df.internalFmt;
        if (!ok) {
            std::fprintf(stderr, "[flare] depth texture FBO incomplete (%dx%d fmt 0x%x)\n", w, h, df.internalFmt);
            glad_glDeleteTextures(1, &depthTex_);
            depthTex_ = 0;
        }
        return ok;
    }

    bool tried_ = false, ok_ = false, debounceDirty_ = true, loggedDraw_ = false;
    float gsTrunc_ = 1.f;
    Shader occSh_{}, debSh_{}, sprSh_{};
    int occDepthLoc_ = -1, occDebLoc_ = -1, occFbLoc_ = -1, occMapLoc_ = -1;
    int debOccLoc_ = -1;
    int sprOccLoc_ = -1, sprTexLoc_ = -1, sprScreenLoc_ = -1, sprScaleLoc_ = -1, sprCenterLoc_ = -1;
    int sprGeomLoc_ = -1, sprUvLoc_ = -1, sprRgbaLoc_ = -1, sprAlphaRefLoc_ = -1, sprGsTruncLoc_ = -1;
    unsigned depthFbo_ = 0, depthTex_ = 0, depthIntFmt_ = 0;
    int depthW_ = 0, depthH_ = 0;
    unsigned cachedFmtFbo_ = 0, cachedRbFmt_ = 0;
    int cachedFmtW_ = 0, cachedFmtH_ = 0, cachedRbDepthBits_ = 0;
    unsigned occFbo_ = 0, occTex_ = 0, debFbo_ = 0, debTex_ = 0;
    unsigned occVao_ = 0, occVbo_ = 0, debVao_ = 0, debVbo_ = 0;
    unsigned sprVao_ = 0, quadVbo_ = 0, sprInstVbo_ = 0;
    std::vector<PrepEntry> preps_;
    std::vector<OccVert> occVerts_;
    std::vector<DebVert> debVerts_;
    std::vector<SprInst> sprInsts_;
    std::vector<LayerRun> layerRuns_;
};

}  // namespace wotm::flaregpu
#endif  // RAYLIB_H
