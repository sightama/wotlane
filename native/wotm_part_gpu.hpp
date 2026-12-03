// ABOUTME: Instanced GPU renderer for billboard particles and debris, plus batched VBO draws for strips, arcs, trails and lines.
// ABOUTME: Replaces rlgl immediate mode in Particles::draw and Scene::drawSprites; pure layout and batching helpers are unit-tested.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace wotm::partgpu {

// One billboard quad instance (40 bytes): expanded on the GPU around (x, y, z) using uAxisX, uAxisY, size and rot.
// Corner (-1,-1) gets (u0, v1), (+1,-1) gets (u1, v1), (+1,+1) gets (u1, v0), (-1,+1) gets (u0, v0).
struct PartInst {
    float x, y, z, size;
    float u0, v0, u1, v1;
    float rot;
    uint8_t rgba[4];
};
static_assert(sizeof(PartInst) == 40, "4-byte aligned per-instance layout for WebGL2 and OpenGL 3.3");

// One arbitrary vertex (24 bytes) for non-billboard particle types (strips, arcs, chains, strite, wake, lines).
struct PartVert {
    float x, y, z, u, v;
    uint8_t rgba[4];
};
static_assert(sizeof(PartVert) == 24, "4-byte aligned particle vertex layout");

struct FogUniforms {
    float eye[3] = {0.f, 0.f, 0.f};
    float row3[4] = {0.f, 0.f, 0.f, 0.f};
    float params[3] = {0.f, 255.f, 0.f};
    float color[3] = {0.f, 0.f, 0.f};
    float splitX = -1.f;
    float gsTrunc = 1.f;
};

struct Cmd {
    enum Kind : uint8_t { InstQuad, Tri, Line } kind = InstQuad;
    unsigned tex = 0;
    int first = 0;
    int count = 0;
    uint8_t blend = 0x44;
    bool premul = false;
    bool depthMask = false;
    bool fge = true;
    bool repS = false;
    float alphaRef = 8.f;
    float axisX[3] = {1.f, 0.f, 0.f};
    float axisY[3] = {0.f, 1.f, 0.f};
};

// CPU-side reference expansion matching instVertexShader(), used by unit tests to verify corner and UV equivalence.
inline void expandQuadCpu(const PartInst &inst, const float axisX[3], const float axisY[3],
                          float outPos[4][3], float outUv[4][2]) {
    const float cs = std::cos(inst.rot), sn = std::sin(inst.rot);
    float ax[3], ay[3];
    for (int a = 0; a < 3; ++a) {
        ax[a] = (axisX[a] * cs + axisY[a] * sn) * inst.size;
        ay[a] = (-axisX[a] * sn + axisY[a] * cs) * inst.size;
    }
    const float cx[4] = {-1.f, 1.f, 1.f, -1.f};
    const float cy[4] = {-1.f, -1.f, 1.f, 1.f};
    const float cz[4] = {0.f, 1.f, 1.f, 0.f};
    const float cw[4] = {1.f, 1.f, 0.f, 0.f};
    const float center[3] = {inst.x, inst.y, inst.z};
    for (int k = 0; k < 4; ++k) {
        for (int a = 0; a < 3; ++a) outPos[k][a] = center[a] + ax[a] * cx[k] + ay[a] * cy[k];
        outUv[k][0] = inst.u0 + (inst.u1 - inst.u0) * cz[k];
        outUv[k][1] = inst.v0 + (inst.v1 - inst.v0) * cw[k];
    }
}

// Pure C++ draw queue that coalesces consecutive identical-state particles into single instanced or batched draws.
class Batch {
public:
    void clear() {
        insts_.clear();
        verts_.clear();
        cmds_.clear();
    }
    bool empty() const { return cmds_.empty(); }
    const std::vector<PartInst> &insts() const { return insts_; }
    const std::vector<PartVert> &verts() const { return verts_; }
    const std::vector<Cmd> &cmds() const { return cmds_; }

    void pushQuad(const PartInst &inst, unsigned tex, uint8_t blend, bool premul, bool depthMask, bool fge,
                  float alphaRef, const float axisX[3], const float axisY[3]) {
        const int idx = int(insts_.size());
        insts_.push_back(inst);
        if (!cmds_.empty()) {
            Cmd &b = cmds_.back();
            if (b.kind == Cmd::InstQuad && b.tex == tex && b.blend == blend && b.premul == premul &&
                b.depthMask == depthMask && b.fge == fge && b.alphaRef == alphaRef &&
                b.axisX[0] == axisX[0] && b.axisX[1] == axisX[1] && b.axisX[2] == axisX[2] &&
                b.axisY[0] == axisY[0] && b.axisY[1] == axisY[1] && b.axisY[2] == axisY[2]) {
                ++b.count;
                return;
            }
        }
        Cmd c{};
        c.kind = Cmd::InstQuad;
        c.tex = tex;
        c.first = idx;
        c.count = 1;
        c.blend = blend;
        c.premul = premul;
        c.depthMask = depthMask;
        c.fge = fge;
        c.repS = false;
        c.alphaRef = alphaRef;
        for (int a = 0; a < 3; ++a) { c.axisX[a] = axisX[a]; c.axisY[a] = axisY[a]; }
        cmds_.push_back(c);
    }

    void pushTri(const PartVert &v0, const PartVert &v1, const PartVert &v2, unsigned tex, uint8_t blend,
                 bool premul, bool depthMask, bool fge, bool repS, float alphaRef) {
        const int idx = int(verts_.size());
        verts_.push_back(v0);
        verts_.push_back(v1);
        verts_.push_back(v2);
        if (!cmds_.empty()) {
            Cmd &b = cmds_.back();
            if (b.kind == Cmd::Tri && b.tex == tex && b.blend == blend && b.premul == premul &&
                b.depthMask == depthMask && b.fge == fge && b.repS == repS && b.alphaRef == alphaRef) {
                b.count += 3;
                return;
            }
        }
        Cmd c{};
        c.kind = Cmd::Tri;
        c.tex = tex;
        c.first = idx;
        c.count = 3;
        c.blend = blend;
        c.premul = premul;
        c.depthMask = depthMask;
        c.fge = fge;
        c.repS = repS;
        c.alphaRef = alphaRef;
        cmds_.push_back(c);
    }

    void pushLine(const PartVert &v0, const PartVert &v1, unsigned tex, uint8_t blend, bool premul,
                  bool depthMask, bool fge, float alphaRef) {
        const int idx = int(verts_.size());
        verts_.push_back(v0);
        verts_.push_back(v1);
        if (!cmds_.empty()) {
            Cmd &b = cmds_.back();
            if (b.kind == Cmd::Line && b.tex == tex && b.blend == blend && b.premul == premul &&
                b.depthMask == depthMask && b.fge == fge && b.alphaRef == alphaRef) {
                b.count += 2;
                return;
            }
        }
        Cmd c{};
        c.kind = Cmd::Line;
        c.tex = tex;
        c.first = idx;
        c.count = 2;
        c.blend = blend;
        c.premul = premul;
        c.depthMask = depthMask;
        c.fge = fge;
        c.repS = false;
        c.alphaRef = alphaRef;
        cmds_.push_back(c);
    }

private:
    std::vector<PartInst> insts_;
    std::vector<PartVert> verts_;
    std::vector<Cmd> cmds_;
};

inline const char *instVertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec4 aCorner;\n"
           "layout(location = 1) in vec4 aCenterSize;\n"
           "layout(location = 2) in vec4 aUvRect;\n"
           "layout(location = 3) in float aRot;\n"
           "layout(location = 4) in vec4 aColor;\n"
           "uniform mat4 uMvp;\n"
           "uniform vec3 uAxisX;\n"
           "uniform vec3 uAxisY;\n"
           "uniform vec3 uFogEye;\n"
           "uniform vec4 uFogRow3;\n"
           "uniform vec3 uFogParams;\n"
           "uniform float uFge;\n"
           "out vec2 fragTexCoord;\n"
           "out vec4 fragColor;\n"
           "out float fragFog;\n"
           "void main() {\n"
           "  float cs = cos(aRot), sn = sin(aRot);\n"
           "  vec3 ax = (uAxisX * cs + uAxisY * sn) * aCenterSize.w;\n"
           "  vec3 ay = (-uAxisX * sn + uAxisY * cs) * aCenterSize.w;\n"
           "  vec3 p = aCenterSize.xyz + ax * aCorner.x + ay * aCorner.y;\n"
           "  fragTexCoord = vec2(mix(aUvRect.x, aUvRect.z, aCorner.z), mix(aUvRect.y, aUvRect.w, aCorner.w));\n"
           "  fragColor = aColor;\n"
           "  float w = dot(uFogRow3.xyz, p - uFogEye) + uFogRow3.w;\n"
           "  float f = 255.0;\n"
           "  if (uFge > 0.5 && w > 0.001) f = clamp(uFogParams.x + uFogParams.z / w, 0.0, uFogParams.y);\n"
           "  fragFog = f / 255.0;\n"
           "  gl_Position = uMvp * vec4(p, 1.0);\n"
           "}\n";
}

inline const char *vertVertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec3 aPos;\n"
           "layout(location = 1) in vec2 aUv;\n"
           "layout(location = 2) in vec4 aColor;\n"
           "uniform mat4 uMvp;\n"
           "uniform vec3 uFogEye;\n"
           "uniform vec4 uFogRow3;\n"
           "uniform vec3 uFogParams;\n"
           "uniform float uFge;\n"
           "out vec2 fragTexCoord;\n"
           "out vec4 fragColor;\n"
           "out float fragFog;\n"
           "void main() {\n"
           "  fragTexCoord = aUv;\n"
           "  fragColor = aColor;\n"
           "  float w = dot(uFogRow3.xyz, aPos - uFogEye) + uFogRow3.w;\n"
           "  float f = 255.0;\n"
           "  if (uFge > 0.5 && w > 0.001) f = clamp(uFogParams.x + uFogParams.z / w, 0.0, uFogParams.y);\n"
           "  fragFog = f / 255.0;\n"
           "  gl_Position = uMvp * vec4(aPos, 1.0);\n"
           "}\n";
}

inline const char *fragmentShader() {
    return "#version 330\n"
           "in vec2 fragTexCoord;\n"
           "in vec4 fragColor;\n"
           "in float fragFog;\n"
           "uniform sampler2D uTex;\n"
           "uniform vec3 uFogColor;\n"
           "uniform float uFogSplit;\n"
           "uniform float uAlphaRef;\n"
           "uniform float uGsTrunc;\n"
           "uniform float uFge;\n"
           "uniform float uPm;\n"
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
           "    t.a = min(as, 1.0);\n"
           "  } else {\n"
           "    t.rgb = min(t.rgb * 1.9922, vec3(1.0));\n"
           "    as = min(t.a * 3.9690, 1.9922);\n"
           "    t.a = min(as, 1.0);\n"
           "  }\n"
           "  if (as * 128.0 <= uAlphaRef) discard;\n"
           "  if (uFogSplit < -1.5) { finalColor = vec4(vec3(1.0 - fragFog), 1.0); return; }\n"
           "  float f = gl_FragCoord.x < uFogSplit ? 1.0 : fragFog;\n"
           "  vec3 c = mix(uFogColor, t.rgb, f);\n"
           "  if (uGsTrunc > 0.5 && uFge > 0.5 && gl_FragCoord.x >= uFogSplit) {\n"
           "    float F = floor(f * 255.0 + 0.001);\n"
           "    c = (floor(F * floor(t.rgb * 255.0 + 0.5) / 256.0) + floor((255.0 - F) * floor(uFogColor * 255.0 + 0.5) / 256.0)) / 255.0;\n"
           "  }\n"
           "  finalColor = uPm > 0.5 ? vec4(c * as, 1.0) : vec4(c, t.a);\n"
           "}\n";
}

}  // namespace wotm::partgpu

#ifdef RAYLIB_H
#include "rlgl.h"
#include "wotm_glsl.hpp"

extern "C" {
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
extern void (*glad_glUniform3f)(int, float, float, float);
extern void (*glad_glUniform4f)(int, float, float, float, float);
extern void (*glad_glUniformMatrix4fv)(int, int, unsigned char, const float *);
extern void (*glad_glActiveTexture)(unsigned);
extern void (*glad_glBindTexture)(unsigned, unsigned);
extern void (*glad_glTexParameteri)(unsigned, unsigned, int);
extern void (*glad_glDrawArrays)(unsigned, int, int);
extern void (*glad_glDrawArraysInstanced)(unsigned, int, int, int);
}

namespace wotm::partgpu {

class ParticleGpu {
public:
    Batch batch;

    ParticleGpu() = default;
    ParticleGpu(const ParticleGpu &) = delete;
    ParticleGpu &operator=(const ParticleGpu &) = delete;

    // Releases all GL objects while a GL context is active (also called on partial init failure or context reset).
    void release() {
        const unsigned defId = rlGetShaderIdDefault();
        if (IsShaderValid(instSh_) && instSh_.id != defId) UnloadShader(instSh_);
        if (IsShaderValid(vertSh_) && vertSh_.id != defId) UnloadShader(vertSh_);
        instSh_ = {}; vertSh_ = {};
        if (glad_glDeleteBuffers) {
            if (quadVbo_) glad_glDeleteBuffers(1, &quadVbo_);
            if (instVbo_) glad_glDeleteBuffers(1, &instVbo_);
            if (vertVbo_) glad_glDeleteBuffers(1, &vertVbo_);
        }
        if (glad_glDeleteVertexArrays) {
            if (instVao_) glad_glDeleteVertexArrays(1, &instVao_);
            if (vertVao_) glad_glDeleteVertexArrays(1, &vertVao_);
        }
        instVao_ = quadVbo_ = instVbo_ = 0;
        vertVao_ = vertVbo_ = 0;
        tried_ = ok_ = false;
    }

    bool ready() {
        if (tried_) return ok_;
        tried_ = true;
        if (!glad_glGenVertexArrays || !glad_glBindVertexArray || !glad_glGenBuffers || !glad_glBindBuffer ||
            !glad_glBufferData || !glad_glBufferSubData || !glad_glVertexAttribPointer || !glad_glVertexAttribDivisor ||
            !glad_glEnableVertexAttribArray || !glad_glUseProgram || !glad_glUniform1f || !glad_glUniform1i ||
            !glad_glUniform3f || !glad_glUniform4f || !glad_glUniformMatrix4fv || !glad_glActiveTexture ||
            !glad_glBindTexture || !glad_glTexParameteri || !glad_glDrawArrays || !glad_glDrawArraysInstanced) {
            return ok_ = false;
        }
        const std::string fs = wotm_glsl::forTarget(fragmentShader(), WOTM_GLSL_ES);
        instSh_ = LoadShaderFromMemory(wotm_glsl::forTarget(instVertexShader(), WOTM_GLSL_ES).c_str(), fs.c_str());
        vertSh_ = LoadShaderFromMemory(wotm_glsl::forTarget(vertVertexShader(), WOTM_GLSL_ES).c_str(), fs.c_str());
        const unsigned defId = rlGetShaderIdDefault();
        if (!IsShaderValid(instSh_) || instSh_.id == defId || !IsShaderValid(vertSh_) || vertSh_.id == defId) {
            std::fprintf(stderr, "[fx] instanced particle shaders failed to compile; using rlgl\n");
            release();
            tried_ = true;
            return ok_ = false;
        }
        loadLocs(instSh_, instLoc_);
        instAxisXLoc_ = GetShaderLocation(instSh_, "uAxisX");
        instAxisYLoc_ = GetShaderLocation(instSh_, "uAxisY");
        loadLocs(vertSh_, vertLoc_);

        // Static unit quad: corners (-1,-1), (+1,-1), (+1,+1), (-1,+1) with UV weights (0,1), (1,1), (1,0), (0,0)
        static const float kQuad[24] = {
            -1.f, -1.f, 0.f, 1.f,
             1.f, -1.f, 1.f, 1.f,
             1.f,  1.f, 1.f, 0.f,
            -1.f, -1.f, 0.f, 1.f,
             1.f,  1.f, 1.f, 0.f,
            -1.f,  1.f, 0.f, 0.f,
        };
        glad_glGenVertexArrays(1, &instVao_);
        glad_glGenBuffers(1, &quadVbo_);
        glad_glGenBuffers(1, &instVbo_);
        glad_glBindVertexArray(instVao_);
        glad_glBindBuffer(kArrayBuffer, quadVbo_);
        glad_glBufferData(kArrayBuffer, sizeof(kQuad), kQuad, kStaticDraw);
        glad_glEnableVertexAttribArray(0);
        glad_glVertexAttribPointer(0, 4, kFloat, 0, 4 * sizeof(float), nullptr);
        glad_glVertexAttribDivisor(0, 0);
        glad_glBindBuffer(kArrayBuffer, instVbo_);
        glad_glEnableVertexAttribArray(1);
        glad_glEnableVertexAttribArray(2);
        glad_glEnableVertexAttribArray(3);
        glad_glEnableVertexAttribArray(4);
        glad_glVertexAttribDivisor(1, 1);
        glad_glVertexAttribDivisor(2, 1);
        glad_glVertexAttribDivisor(3, 1);
        glad_glVertexAttribDivisor(4, 1);

        glad_glGenVertexArrays(1, &vertVao_);
        glad_glGenBuffers(1, &vertVbo_);
        glad_glBindVertexArray(vertVao_);
        glad_glBindBuffer(kArrayBuffer, vertVbo_);
        glad_glEnableVertexAttribArray(0);
        glad_glVertexAttribPointer(0, 3, kFloat, 0, sizeof(PartVert), reinterpret_cast<const void *>(offsetof(PartVert, x)));
        glad_glEnableVertexAttribArray(1);
        glad_glVertexAttribPointer(1, 2, kFloat, 0, sizeof(PartVert), reinterpret_cast<const void *>(offsetof(PartVert, u)));
        glad_glEnableVertexAttribArray(2);
        glad_glVertexAttribPointer(2, 4, kUByte, 1, sizeof(PartVert), reinterpret_cast<const void *>(offsetof(PartVert, rgba)));

        glad_glBindBuffer(kArrayBuffer, 0);
        glad_glBindVertexArray(0);
        return ok_ = true;
    }

    // Uploads all queued particle instances and vertices in at most two orphaned stream uploads, then replays
    // commands in exact painter's order. `setBlend(blend)` applies GS blend mode via rlgl.
    template <class BlendFn>
    void flush(const FogUniforms &fog, const BlendFn &setBlend) {
        if (batch.empty() || !ok_) { batch.clear(); return; }
        rlDrawRenderBatchActive();

        const Matrix a = rlGetMatrixModelview(), b = rlGetMatrixProjection();
        const float mvp[16] = {
            a.m0 * b.m0 + a.m1 * b.m4 + a.m2 * b.m8 + a.m3 * b.m12,     a.m0 * b.m1 + a.m1 * b.m5 + a.m2 * b.m9 + a.m3 * b.m13,
            a.m0 * b.m2 + a.m1 * b.m6 + a.m2 * b.m10 + a.m3 * b.m14,    a.m0 * b.m3 + a.m1 * b.m7 + a.m2 * b.m11 + a.m3 * b.m15,
            a.m4 * b.m0 + a.m5 * b.m4 + a.m6 * b.m8 + a.m7 * b.m12,     a.m4 * b.m1 + a.m5 * b.m5 + a.m6 * b.m9 + a.m7 * b.m13,
            a.m4 * b.m2 + a.m5 * b.m6 + a.m6 * b.m10 + a.m7 * b.m14,    a.m4 * b.m3 + a.m5 * b.m7 + a.m6 * b.m11 + a.m7 * b.m15,
            a.m8 * b.m0 + a.m9 * b.m4 + a.m10 * b.m8 + a.m11 * b.m12,   a.m8 * b.m1 + a.m9 * b.m5 + a.m10 * b.m9 + a.m11 * b.m13,
            a.m8 * b.m2 + a.m9 * b.m6 + a.m10 * b.m10 + a.m11 * b.m14,  a.m8 * b.m3 + a.m9 * b.m7 + a.m10 * b.m11 + a.m11 * b.m15,
            a.m12 * b.m0 + a.m13 * b.m4 + a.m14 * b.m8 + a.m15 * b.m12, a.m12 * b.m1 + a.m13 * b.m5 + a.m14 * b.m9 + a.m15 * b.m13,
            a.m12 * b.m2 + a.m13 * b.m6 + a.m14 * b.m10 + a.m15 * b.m14, a.m12 * b.m3 + a.m13 * b.m7 + a.m14 * b.m11 + a.m15 * b.m15,
        };

        const auto &insts = batch.insts();
        const auto &verts = batch.verts();
        if (!insts.empty()) {
            glad_glBindBuffer(kArrayBuffer, instVbo_);
            glad_glBufferData(kArrayBuffer, ptrdiff_t(insts.size() * sizeof(PartInst)), nullptr, kStreamDraw);
            glad_glBufferSubData(kArrayBuffer, 0, ptrdiff_t(insts.size() * sizeof(PartInst)), insts.data());
        }
        if (!verts.empty()) {
            glad_glBindBuffer(kArrayBuffer, vertVbo_);
            glad_glBufferData(kArrayBuffer, ptrdiff_t(verts.size() * sizeof(PartVert)), nullptr, kStreamDraw);
            glad_glBufferSubData(kArrayBuffer, 0, ptrdiff_t(verts.size() * sizeof(PartVert)), verts.data());
        }
        glad_glBindBuffer(kArrayBuffer, 0);

        rlDisableBackfaceCulling();
        rlDisableDepthMask();
        glad_glActiveTexture(kTexture0);

        int boundProg = 0;   // 1 = instSh_, 2 = vertSh_
        unsigned curTex = 0;
        int curBlend = -1;
        bool curDepthMask = false;
        bool curFge = true, curPm = false, stateInit = false;
        float curAlphaRef = -1.f;
        float curAxisX[3] = {0.f, 0.f, 0.f}, curAxisY[3] = {0.f, 0.f, 0.f};
        bool axisInit = false;

        auto bindViewUniforms = [&](const Locs &L) {
            glad_glUniformMatrix4fv(L.mvp, 1, 0, mvp);
            glad_glUniform1i(L.tex, 0);
            glad_glUniform3f(L.fogEye, fog.eye[0], fog.eye[1], fog.eye[2]);
            glad_glUniform4f(L.fogRow3, fog.row3[0], fog.row3[1], fog.row3[2], fog.row3[3]);
            glad_glUniform3f(L.fogParams, fog.params[0], fog.params[1], fog.params[2]);
            glad_glUniform3f(L.fogColor, fog.color[0], fog.color[1], fog.color[2]);
            glad_glUniform1f(L.fogSplit, fog.splitX);
            glad_glUniform1f(L.gsTrunc, fog.gsTrunc);
        };

        for (const Cmd &c : batch.cmds()) {
            if (c.count <= 0) continue;
            // rlSetBlendMode flushes rlgl's batch, which unconditionally unbinds VAO and program even when empty.
            // Apply blend changes before binding our program and VAO, and rebind them after any blend change.
            if (int(c.blend) != curBlend) {
                setBlend(c.blend);
                curBlend = int(c.blend);
                boundProg = 0;
                curTex = 0;
            }
            const int wantProg = c.kind == Cmd::InstQuad ? 1 : 2;
            const Locs &L = wantProg == 1 ? instLoc_ : vertLoc_;
            if (boundProg != wantProg) {
                boundProg = wantProg;
                glad_glUseProgram(wantProg == 1 ? instSh_.id : vertSh_.id);
                bindViewUniforms(L);
                glad_glBindVertexArray(wantProg == 1 ? instVao_ : vertVao_);
                if (wantProg == 1) glad_glBindBuffer(kArrayBuffer, instVbo_);
                stateInit = false;
                axisInit = false;
            }
            if (c.depthMask != curDepthMask) {
                curDepthMask = c.depthMask;
                if (curDepthMask) rlEnableDepthMask(); else rlDisableDepthMask();
            }
            if (!stateInit || c.fge != curFge) { glad_glUniform1f(L.fge, c.fge ? 1.f : 0.f); curFge = c.fge; }
            if (!stateInit || c.premul != curPm) { glad_glUniform1f(L.pm, c.premul ? 1.f : 0.f); curPm = c.premul; }
            if (!stateInit || c.alphaRef != curAlphaRef) { glad_glUniform1f(L.alphaRef, c.alphaRef); curAlphaRef = c.alphaRef; }
            stateInit = true;

            if (c.tex != curTex) {
                glad_glBindTexture(kTexture2D, c.tex);
                curTex = c.tex;
            }
            if (c.repS && c.tex) glad_glTexParameteri(kTexture2D, kTexWrapS, int(kRepeat));

            if (c.kind == Cmd::InstQuad) {
                if (!axisInit || std::memcmp(curAxisX, c.axisX, 12) != 0 || std::memcmp(curAxisY, c.axisY, 12) != 0) {
                    glad_glUniform3f(instAxisXLoc_, c.axisX[0], c.axisX[1], c.axisX[2]);
                    glad_glUniform3f(instAxisYLoc_, c.axisY[0], c.axisY[1], c.axisY[2]);
                    std::memcpy(curAxisX, c.axisX, 12);
                    std::memcpy(curAxisY, c.axisY, 12);
                    axisInit = true;
                }
                const size_t base = size_t(c.first) * sizeof(PartInst);
                glad_glVertexAttribPointer(1, 4, kFloat, 0, sizeof(PartInst), reinterpret_cast<const void *>(base + offsetof(PartInst, x)));
                glad_glVertexAttribPointer(2, 4, kFloat, 0, sizeof(PartInst), reinterpret_cast<const void *>(base + offsetof(PartInst, u0)));
                glad_glVertexAttribPointer(3, 1, kFloat, 0, sizeof(PartInst), reinterpret_cast<const void *>(base + offsetof(PartInst, rot)));
                glad_glVertexAttribPointer(4, 4, kUByte, 1, sizeof(PartInst), reinterpret_cast<const void *>(base + offsetof(PartInst, rgba)));
                glad_glDrawArraysInstanced(kTriangles, 0, 6, c.count);
            } else {
                glad_glDrawArrays(c.kind == Cmd::Line ? kLines : kTriangles, c.first, c.count);
            }

            if (c.repS && c.tex) glad_glTexParameteri(kTexture2D, kTexWrapS, int(kClampEdge));
        }

        glad_glBindBuffer(kArrayBuffer, 0);
        glad_glBindTexture(kTexture2D, 0);
        glad_glBindVertexArray(0);
        glad_glUseProgram(0);
        if (!curDepthMask) rlEnableDepthMask();
        rlEnableBackfaceCulling();
        batch.clear();
    }

private:
    struct Locs {
        int mvp = -1, tex = -1, fogEye = -1, fogRow3 = -1, fogParams = -1, fogColor = -1;
        int fogSplit = -1, alphaRef = -1, gsTrunc = -1, fge = -1, pm = -1;
    };
    static void loadLocs(const Shader &sh, Locs &L) {
        L.mvp = GetShaderLocation(sh, "uMvp");
        L.tex = GetShaderLocation(sh, "uTex");
        L.fogEye = GetShaderLocation(sh, "uFogEye");
        L.fogRow3 = GetShaderLocation(sh, "uFogRow3");
        L.fogParams = GetShaderLocation(sh, "uFogParams");
        L.fogColor = GetShaderLocation(sh, "uFogColor");
        L.fogSplit = GetShaderLocation(sh, "uFogSplit");
        L.alphaRef = GetShaderLocation(sh, "uAlphaRef");
        L.gsTrunc = GetShaderLocation(sh, "uGsTrunc");
        L.fge = GetShaderLocation(sh, "uFge");
        L.pm = GetShaderLocation(sh, "uPm");
    }

    static constexpr unsigned kArrayBuffer = 0x8892, kStaticDraw = 0x88E4, kStreamDraw = 0x88E0;
    static constexpr unsigned kTexture2D = 0x0DE1, kTexture0 = 0x84C0;
    static constexpr unsigned kTexWrapS = 0x2802, kRepeat = 0x2901, kClampEdge = 0x812F;
    static constexpr unsigned kFloat = 0x1406, kUByte = 0x1401, kLines = 0x0001, kTriangles = 0x0004;

    bool tried_ = false, ok_ = false;
    Shader instSh_{}, vertSh_{};
    Locs instLoc_{}, vertLoc_{};
    int instAxisXLoc_ = -1, instAxisYLoc_ = -1;
    unsigned instVao_ = 0, quadVbo_ = 0, instVbo_ = 0;
    unsigned vertVao_ = 0, vertVbo_ = 0;
};

}  // namespace wotm::partgpu
#endif  // RAYLIB_H
