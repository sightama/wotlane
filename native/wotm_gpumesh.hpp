// ABOUTME: Meshes whose vertex math runs on the GPU (WOTM_GPUMESH): the object-space vertex layout kept on the GPU, the packing of a
// ABOUTME: slot's triangles into it, the per-draw uniform block and the vertex shader that skins, transforms and lights like Scene::emitVerts.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace wotm::gpumesh {

// One vertex in object space, as the mesh decoder left it (wotm::Vtx): position, UV, the weight of bone x, the raw normal, the raw
// GS color, the three bone codes and the section's FGE
struct MVtx {
    float x, y, z, u, v, w;
    int8_t nx, ny, nz;
    uint8_t fge;
    uint8_t r, g, b, a;
    uint8_t cx, cy, cz, pad;
};
static_assert(sizeof(MVtx) == 36, "attribute offsets in Scene's mesh arena");

// Consecutive vertices whose faces cull (GL_CULL_FACE, the VU1's back face test) or don't
struct Run { uint32_t start, n; bool cull; };

// The triangles of `slot` (all of them unless the mesh uses several slots: `multi`), in Scene::emitVerts's order, into `out`, with
// the runs of culled and unculled faces in `runs`. V is wotm::Vtx (a template so the unit tests don't need raylib).
template <class V> void pack(const std::vector<V> &tris, uint32_t slot, bool multi, std::vector<MVtx> &out, std::vector<Run> &runs) {
    out.clear();
    runs.clear();
    for (size_t k = 0; k + 2 < tris.size(); k += 3) {
        if (multi && tris[k].slot != slot) continue;
        const bool cull = tris[k].cull != 0;
        if (runs.empty() || runs.back().cull != cull) runs.push_back({uint32_t(out.size()), 0, cull});
        runs.back().n += 3;
        for (int c = 0; c < 3; ++c) {
            const V &s = tris[k + c];
            out.push_back(MVtx{s.x, s.y, s.z, s.u, s.v, s.w, s.nx, s.ny, s.nz, s.fge, s.r, s.g, s.b, s.a, s.cx, s.cy, s.cz, 0});
        }
    }
}

// Bookkeeping of the vertex arena (Scene's meshVbo_): a piece's vertices are packed in once and stay until the arena is full. A
// full arena starts over, but at most once every kResetSpacing lists: content with more unique vertices than the arena (a stage
// whose pieces don't all fit) would otherwise refill the whole arena on every frame, and between resets the pieces that don't fit
// stay on the CPU path (residentDraw for the static ones, emitVerts for the rest).
struct Arena {
    static constexpr long kResetSpacing = 600;   // drawLists (10 s of one view at 60 Hz)
    size_t cap = 0, used = 0;
    long resets = 0, lastReset = -kResetSpacing;   // in lists
    bool wantReset = false;                        // the next drawList starts with the queue empty and calls reset
    // Reserves n vertices at list `now`: their offset, or -1 when they don't fit
    long alloc(size_t n, long now) {
        if (used + n <= cap) { const long off = long(used); used += n; return off; }
        if (now - lastReset >= kResetSpacing) wantReset = true;
        return -1;
    }
    void reset(long now) { used = 0; wantReset = false; ++resets; lastReset = now; }
};

// Per-draw uniforms (`uniform vec4 U[kVec4s]` in the vertex shader), what Scene::emitVerts reads for a chunk:
//   U[0..3]   rows of the object matrix (the skinned items' skinM), row 3 = translation (wotm::xform)
//   U[4]      the vertex color multiplier (DrawItem::color)
//   U[5]      xyz the lengths of the matrix rows (Scene::rowLengths), w the alpha fade
//   U[6]      xy the UV offset, z fogBurnThru (clamped like shaderNormalVals), w the zBufferFudge scale (1 = none)
//   U[7]      x the light (kLight*), y the specular, z GS mode (1/0), w forced opaque (1/0)
//   U[8]      x premultiplied (1/0), y the shader mode, z skinned (1/0), w the number of point lights
//   U[9..12]  the four light directions: in object space (kLightOwn) or in the world (kLightWorld), x4096
//   U[13..15] the three light colors
//   U[16..18] point lights: xyz ptRel, w falloff
//   U[19..21] point lights: rgb color
//   U[22..25] environment map (Scene::envUv): rows of the view's worldToScreenMat
//   U[26]     xyz the eye's right axis, w the normal's weight (DrawItem::envK)
//   U[27]     xyz the eye's down axis, w the map (DrawItem::env; 0 = the packet UV)
//   U[28]     the ViewDef's offX, offY, w, h
enum : int { kLightNone = 0, kLightWorld = 1, kLightOwn = 2, kLightPoint = 3 };
constexpr int kVec4s = 29;
constexpr int kPalVec4s = 128;   // 32 matrices of the palette (slot = (code & 0x7F) / 4)

struct Uniforms {
    float u[kVec4s][4] = {};
    void row(int i, float x, float y, float z, float w) { u[i][0] = x; u[i][1] = y; u[i][2] = z; u[i][3] = w; }
};

// One queued GPU mesh draw (Scene::meshDraw): its program, vertex array and texture, the MVP, U and palette (kPalVec4s vectors, or
// null when not skinned) to load, and the arena range with its cull runs
struct DrawRec {
    unsigned prog = 0, vao = 0, tex = 0;
    const float *mvp = nullptr, *u = nullptr, *pal = nullptr;
    long off = 0;
    std::vector<Run> runs;
};

// Issues a run of GPU mesh draws with only the GL calls that change between them. Gl has useProgram, bindVertexArray, activeTexture0,
// bindTexture, cull(on), mvp, uniforms, palette (the program's uniform loads) and draw(first, count). `fresh`: something else used GL
// since the last draw, so the bindings (program, vertex array, active unit, texture) are made again and the culling is taken as off;
// the program's uniforms are not loaded again, since GL keeps them per program. The culling may be left on (VtxStream::flush turns it off).
class Binder {
public:
    template <class Gl> void draw(Gl &gl, const DrawRec &r, bool fresh) {
        if (fresh) { bound_ = false; cull_ = false; }
        if (!bound_ || r.prog != prog_) { gl.useProgram(r.prog); prog_ = r.prog; }
        if (!bound_ || r.vao != vao_) { gl.bindVertexArray(r.vao); vao_ = r.vao; }
        if (!bound_) gl.activeTexture0();
        if (!bound_ || r.tex != tex_) { gl.bindTexture(r.tex); tex_ = r.tex; }
        bound_ = true;
        if (uniProg_ != r.prog) { uniProg_ = r.prog; mvpSet_ = false; pal_.clear(); }   // another program: its uniforms are unknown
        if (!mvpSet_ || std::memcmp(mvp_, r.mvp, sizeof mvp_) != 0) { gl.mvp(r.mvp); std::memcpy(mvp_, r.mvp, sizeof mvp_); mvpSet_ = true; }
        gl.uniforms(r.u);
        if (r.pal) {
            const size_t n = size_t(kPalVec4s) * 4;
            if (pal_.size() != n || std::memcmp(pal_.data(), r.pal, n * sizeof(float)) != 0) { gl.palette(r.pal); pal_.assign(r.pal, r.pal + n); }
        }
        for (const Run &run : r.runs) {
            if (run.cull != cull_) { gl.cull(run.cull); cull_ = run.cull; }
            gl.draw(r.off + long(run.start), run.n);
        }
    }

private:
    bool bound_ = false, cull_ = false, mvpSet_ = false;
    unsigned prog_ = 0, vao_ = 0, tex_ = 0, uniProg_ = 0;
    float mvp_[16] = {};
    std::vector<float> pal_;   // the palette last loaded into uniProg_
};

// What still holds of the bindings as VtxStream::flush walks its queue: the stream's own (its program, that program's uniforms, the
// active unit) and a run of GPU mesh draws' (Binder's `fresh`). A state change that keeps the bindings (blending, depth mask) leaves
// both; any other state change breaks both; a mesh draw breaks the stream's own and a stream draw ends a run of mesh draws
class FlushBindings {
public:
    void state(bool keepsBindings) {
        if (!keepsBindings) own_ = meshRun_ = false;
    }
    bool meshDraw() {   // whether this mesh draw binds afresh (Binder's `fresh`)
        const bool fresh = !meshRun_;
        meshRun_ = true;
        own_ = false;
        return fresh;
    }
    bool ownDraw() {   // whether this stream draw binds its program again
        const bool rebind = !own_;
        own_ = true;
        meshRun_ = false;
        return rebind;
    }

private:
    bool own_ = false, meshRun_ = false;
};

// The palette skinning both vertex shaders run (Scene::skinVertexPM): bxf, one bone's four rows of Pal; bone, the bone code to its
// row; skin(), mPos weighted over three bones, w1 = w, w2 = frac(w * 2048), w3 = 1 - w1 - w2. The shader declares mPos, mW, mBones and
// Pal before it
#define WOTM_GPUMESH_SKIN                                                                                                         \
    "vec3 bxf(int b, vec3 p) { return p.x * Pal[b].xyz + p.y * Pal[b + 1].xyz + p.z * Pal[b + 2].xyz + Pal[b + 3].xyz; }\n"  \
    "int bone(float code) { return (int(code) & 127) / 4 * 4; }\n"                                                            \
    "vec3 skin() {\n"                                                                                                         \
    "  float s = mW * 2048.0; float w2 = s - trunc(s); float w3 = 1.0 - mW - w2;\n"                                           \
    "  vec3 q = vec3(0.0);\n"                                                                                                 \
    "  if (mW != 0.0) q += bxf(bone(mBones.x), mPos) * mW;\n"                                                                 \
    "  if (w2 != 0.0) q += bxf(bone(mBones.y), mPos) * w2;\n"                                                                 \
    "  if (w3 != 0.0) q += bxf(bone(mBones.z), mPos) * w3;\n"                                                                 \
    "  return q;\n"                                                                                                           \
    "}\n"

// The vertex shader (GLSL 330; wotm_glsl::forTarget makes it ES 3.00). Its outputs and fog are those of Scene's draw shader, so it pairs
// with that fragment shader. Every step follows Scene::emitVerts: skinVertexPM, xform, the fudge, vertexRgb (pointRgb, unlit, parallel
// lights with the bone-rotated normal truncated to integers), the GS color and alpha, then the shaderNormal flags.
inline const char *vertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec3 mPos; layout(location = 1) in vec2 mUv; layout(location = 2) in float mW;\n"
           // mNrm: the raw normal and FGE (bytes); mCol: the raw GS color; mBones: the bone codes
           "layout(location = 3) in vec4 mNrm; layout(location = 4) in vec4 mCol; layout(location = 5) in vec4 mBones;\n"
           "uniform mat4 mvp; uniform vec3 fogEye; uniform vec4 fogRow3; uniform vec3 fogParams;\n"
           "uniform vec4 U[29]; uniform vec4 Pal[128];\n"
           "out vec2 fragTexCoord; out vec4 fragColor; out float fragFog; out float fragGsA; out float fragPm; out float fragMode; out float fragFge;\n"
           "vec3 xf(int r, vec3 p) { return p.x * U[r].xyz + p.y * U[r + 1].xyz + p.z * U[r + 2].xyz + U[r + 3].xyz; }\n"
           WOTM_GPUMESH_SKIN
           "void main() {\n"
           "  bool skinned = U[8].z > 0.5;\n"
           "  vec3 p = xf(0, skinned ? skin() : mPos);\n"
           "  if (U[6].w != 1.0) p = fogEye + (p - fogEye) * U[6].w;\n"
           // vertex color in GS units (Scene::vertexRgb)
           "  vec3 vc = mCol.rgb * U[4].rgb; vec3 c;\n"
           "  int light = int(U[7].x + 0.5), env = int(U[27].w + 0.5);\n"
           // the normal rotated by bone x and truncated, as VU1's skinning loop writes it (vertexRgb, envNormal)
           "  vec3 nb = mNrm.xyz;\n"
           "  if (skinned) { int b = bone(mBones.x); nb = trunc(nb.x * Pal[b].xyz + nb.y * Pal[b + 1].xyz + nb.z * Pal[b + 2].xyz); }\n"
           "  if (light == 3) {\n"
           "    vec3 n = mNrm.xyz / 128.0; vec3 acc = vc;\n"
           "    for (int k = 0; k < 3; ++k) {\n"
           "      if (float(k) >= U[8].w) break;\n"
           "      vec3 d = mPos + U[16 + k].xyz;\n"
           "      float d2 = d.x * d.x + d.y * d.y + d.z * d.z;\n"
           "      float dt = -(d.x * n.x) - d.y * n.y - d.z * n.z;\n"
           "      if (!(d2 > 0.0)) continue;\n"
           "      acc += U[19 + k].rgb * min(0.5, max(0.0, dt) * U[16 + k].w / d2);\n"
           "    }\n"
           "    c = acc;\n"
           "  } else if (light == 0) c = vc;\n"
           "  else {\n"
           "    vec3 n = nb;\n"
           "    vec4 d;\n"
           "    if (light == 2) {\n"
           "      for (int i = 0; i < 4; ++i) d[i] = max(0.0, (n.x * U[9 + i].x + n.y * U[9 + i].y + n.z * U[9 + i].z) / 4096.0);\n"
           "    } else {\n"
           "      vec3 w = vec3(0.0);\n"
           "      for (int r = 0; r < 3; ++r) if (U[5][r] > 1e-6) w += n[r] * U[r].xyz / U[5][r];\n"
           "      for (int i = 0; i < 4; ++i) d[i] = max(0.0, (w.x * U[9 + i].x + w.y * U[9 + i].y + w.z * U[9 + i].z) / 4096.0);\n"
           "    }\n"
           "    float s = d.w; s *= s; s *= s; s *= s; s *= s;\n"
           "    c = vc * (U[13].rgb * d.x + U[14].rgb * d.y + U[15].rgb * d.z) + U[7].y * s;\n"
           "  }\n"
           "  c = floor(clamp(c, 0.0, 255.0));\n"
           // raw GS color and alpha in GS mode; otherwise the color doubled and alpha x4 (Scene::emitVerts)
           "  bool gs = U[7].z > 0.5;\n"
           "  c = min(vec3(255.0), c * (gs ? 1.0 : 2.0));\n"
           "  float a = U[7].w > 0.5 ? 255.0 : floor(min(255.0, mCol.a * U[5].w * (gs ? 1.0 : 4.0)));\n"
           "  fragColor = vec4(c, a) / 255.0;\n"
           "  fragTexCoord = mUv + U[6].xy;\n"
           // environment map UV (Scene::envUv); behind the camera the packet UV stays
           "  if (env != 0) {\n"
           "    vec3 nw = (nb.x * U[0].xyz + nb.y * U[1].xyz + nb.z * U[2].xyz) / 4096.0;\n"
           "    vec3 d = p - fogEye;\n"
           "    float q = U[25].x * d.x + U[25].y * d.y + U[25].z * d.z + U[25].w;\n"
           "    if (q > 1e-3) {\n"
           "      float X = (U[22].x * d.x + U[22].y * d.y + U[22].z * d.z + U[22].w) / q;\n"
           "      float Y = (U[23].x * d.x + U[23].y * d.y + U[23].z * d.z + U[23].w) / q;\n"
           "      float k = U[26].w;\n"
           "      float ex = k * (U[26].x * nw.x + U[26].y * nw.y + U[26].z * nw.z), ey = k * (U[27].x * nw.x + U[27].y * nw.y + U[27].z * nw.z);\n"
           "      if (env == 1) { float f = 1.0 - 0.05 * abs(k); fragTexCoord = vec2(0.5 + ex + f * (X - U[28].x) / U[28].z, 0.5 - ey - f * (Y - U[28].y) / U[28].w); }\n"
           "      else fragTexCoord = vec2(ex + (X - U[28].x + U[28].z * 0.5) / 1024.0, ey + (Y - U[28].y + U[28].w * 0.5) / 256.0);\n"
           "    }\n"
           "  }\n"
           "  fragGsA = gs ? 1.0 : 0.0; fragPm = U[8].x; fragMode = U[8].y; fragFge = mNrm.w > 0.5 ? 1.0 : 0.0;\n"
           "  float w = dot(fogRow3.xyz, p - fogEye) + fogRow3.w;\n"
           "  float f = 255.0;\n"
           "  if (fragFge > 0.5 && w > 0.001) f = clamp(U[6].z + fogParams.x + fogParams.z / w, 0.0, fogParams.y);\n"
           "  fragFog = f / 255.0;\n"
           "  gl_Position = mvp * vec4(p, 1.0);\n"
           "}\n";
}

// A shadow silhouette's coverage from the same vertices (Scene::shadowTexture, GpuSilhouette::render): each caster skinned and
// placed as Scene::forEachTriPos does (M: the object matrix's rows, M[0].w = 1 when skinned; Pal: the palette), then taken into the
// light frame as Scene::shadowCorners does, d = p - origin, clip = (d . R, d . U) / extent (Light: origin and extent, R, U). The
// tile's viewport does the rest; every fragment is covered.
inline const char *silhouetteVertexShader() {
    return "#version 330\n"
           "layout(location = 0) in vec3 mPos; layout(location = 2) in float mW; layout(location = 5) in vec4 mBones;\n"
           "uniform vec4 M[4]; uniform vec4 Pal[128]; uniform vec4 Light[3];\n"
           "vec3 xf(vec3 p) { return p.x * M[0].xyz + p.y * M[1].xyz + p.z * M[2].xyz + M[3].xyz; }\n"
           WOTM_GPUMESH_SKIN
           "void main() {\n"
           "  vec3 p = xf(M[0].w > 0.5 ? skin() : mPos);\n"
           "  vec3 d = p - Light[0].xyz;\n"
           "  gl_Position = vec4((d.x * Light[1].x + d.y * Light[1].y + d.z * Light[1].z) / Light[0].w,\n"
           "                     (d.x * Light[2].x + d.y * Light[2].y + d.z * Light[2].z) / Light[0].w, 0.0, 1.0);\n"
           "}\n";
}
inline const char *silhouetteFragmentShader() {
    return "#version 330\n"
           "out vec4 finalColor;\n"
           "void main() { finalColor = vec4(0.0, 0.0, 0.0, 1.0); }\n";
}

}  // namespace wotm::gpumesh
