// ABOUTME: Level patches (mods/<mod>/levels/<STAGE>.json), pure part: moves, turns, deletes and copies stage objects in the stage
// ABOUTME: image in guest RAM, plus "grid", "walls", "clear" and the traffic and pedestrian net cuts, by the rules and order of tools/lvl.py.
#include "wotm_levelpatch.hpp"

#include "wotm_detmath.hpp"
#include "wotm_guestmem.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

// Upstream's native/runtime/wotm_levelpatch.inc (yanm1103/War_of_the_Monsters_recomp), ported. The rules are those of FORMATS.md
// ("Stage objects", "Stage collision"); tools/lvl.py patch applies the same patch to the disc's image, in the same order and with the
// same arithmetic, and checks the collision of the result. New nodes (a ROTATE in place of a TRANSLATE that turns, a GROUP holding the
// original and its copies, each copy's cloned spine with the animation state of its animated parts, rewritten actions, the ANIM_MGR
// that registers the cloned CHAR_INSTANCEs, collision paths and cell list nodes) go to the arena (kArena), cleared on every load. Each
// entry checks what it may take from the arena and from the 1024 Interactives before it writes; one that does not fit is skipped whole.
//
// Determinism: what this file computes reaches guest RAM in network matches, so every build and machine must write the same bits. It is
// compiled on its own with the strict float rules (like wotm_stagemap.cpp), takes sin/cos/atan2 from wotm::detmath (not the system
// libm, which differs between machines), and writes guest RAM through wotm::guestmem (the rollback snapshot's written-page marks).
// std::hypot is replaced by sqrt(x*x + y*y) (exact operations; libm hypot differs between machines).

namespace wotm::levelpatch
{
namespace
{
constexpr uint32_t kMask = 0x0FFFFFFFu, kRamMask = guestmem::kRamMask;
constexpr double kFromTol = 0.5, kPi = 3.14159265358979323846;
enum Op : uint32_t { OBJECT = 0, GROUP = 1, LOD = 2, TRANSLATE = 3, ROTATE = 4, SWITCH = 6, ANIM_MGR = 7, CONTROL = 8, NUL = 9,
                     COLL_VOL = 10, COLL_GRID = 15, ANIM_XFORM = 17, PART_EMITTER = 22, ACTION_DATA = 23, CHAR_INSTANCE = 25,
                     SCALE = 30, DESTRUCTIBLE = 31, SKEL_BONE = 35, ANIM_SCALE = 38, INTERACTIVE = 39, POLY_COLL = 42 };
const char *opName(uint32_t o)   // tools/ngp.py OPNAMES
{
    static const char *const names[] = {"OBJECT", "GROUP", "LOD", "TRANSLATE", "ROTATE", "LIGHT", "SWITCH", "ANIM_MGR", "CONTROL", "NULL",
                                        "COLL_VOL", "COLL_TRIG", "CHAR_ANIM", "TERRAIN", "TERRAIN_OBJ", "COLL_GRID", "PART_MGR",
                                        "ANIM_XFORM", "BSP", "PARTICLE", "PART_FIELD", "PART_VISUAL", "PART_EMITTER", "ACTION_DATA",
                                        "CHARACTER", "CHAR_INSTANCE", "op26", "op27", "op28", "op29", "SCALE", "DESTRUCTIBLE",
                                        "DESTRUCT_TABLE", "ANIM_CONTROL", "ANIM_BLEND", "SKEL_BONE", "ANIM_PLAYER", "CAMERA",
                                        "ANIM_SCALE", "INTERACTIVE", "ATTACHPT", "SCRIPT", "POLY_COLL", "ANIM_PROC"};
    return o < sizeof names / sizeof *names ? names[o] : "op?";
}
// Deep copy (lvl.py: ANIM_OPS, ANIM_STATE_OPS, CB_OPS, PICKUP_IDS...): animated parts; the animated nodes that keep per-instance state
// (the CHAR_INSTANCE and its ANIM_XFORM/ANIM_SCALE); the ops through which dbsTraverse calls dbProcInteractive when they have an id;
// pickup ids (one per instance), left alone, and the DESTRUCTIBLE's "never loses health" range
bool animOp(uint32_t o) { return o == CHAR_INSTANCE || o == ANIM_XFORM || o == SKEL_BONE || o == ANIM_SCALE; }
bool animStateOp(uint32_t o) { return o == ANIM_XFORM || o == ANIM_SCALE; }
constexpr uint32_t kPickupBase = 0x1388;       // a pickup's type is its id1 minus this (createPickup)
constexpr uint32_t kHpMax = 32767;             // Destructible::takeHit computes (int)health * 65535, which overflows above this
constexpr uint32_t kHpMinDamage = 5;           // minimum damage of hit point classes 2 to 6: a hit below it does nothing
constexpr uint32_t kId2Max = 0x7FF;            // ActAnim::ids.anim and _hierhead::id2 have 11 bits
constexpr uint16_t kActAnimMonster = 0x1800;   // ACTANIM_PLAYER | ACTANIM_AI: the target is a monster
bool cbOp(uint32_t o) { return o <= 4 || o == 6 || o == 11 || o == 17 || o == 30 || o == 40 || o == 41; }
constexpr uint32_t kPickupLo = 0x12C0, kPickupHi = 0x13EC, kExclLo = 0x7D0, kExclHi = 0x898, kKeepLo = 0x1A90, kKeepHi = 0x1B58;
constexpr int64_t kInteractives = 1024, kInteractiveSpare = 32;   // Interactives::s_dbInteractive, unchecked; spare for monsters etc.
// Actions (ActionDispatch.cpp, lvl.py GLOBAL_ACTS/DOMINO_OFF): ANIM, RUNSCRIPT and GENERICEVENT act on a fixed part of the stage (a copy
// drops them); DelayAction::doIt ignores type 6 (what a DOMINO whose target was deleted becomes)
bool globalAct(uint32_t t) { return t == 2 || t == 12 || t == 14; }
constexpr uint16_t kDominoOff = 6;

struct V3 { double v[3]; };
struct M4 { double m[4][4]; };
M4 identM() { M4 r{}; for (int i = 0; i < 4; ++i) r.m[i][i] = 1.0; return r; }
M4 translateM(double x, double y, double z) { M4 r = identM(); r.m[3][0] = x; r.m[3][1] = y; r.m[3][2] = z; return r; }
// row vectors (p' = p * M): mul(a, b) applies a first
M4 mul(const M4 &a, const M4 &b)
{
    M4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}
V3 xform(const M4 &m, const V3 &p)
{
    V3 r;
    for (int c = 0; c < 3; ++c) r.v[c] = p.v[0] * m.m[0][c] + p.v[1] * m.m[1][c] + p.v[2] * m.m[2][c] + m.m[3][c];
    return r;
}
bool invAffine(const M4 &m, M4 &out)
{
    const auto &a = m.m;
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (std::fabs(det) < 1e-12) return false;
    const double i[3][3] = {{(a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det, (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det,
                             (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det},
                            {(a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det, (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det,
                             (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det},
                            {(a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det, (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det,
                             (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det}};
    out = identM();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) out.m[r][c] = i[r][c];
    for (int c = 0; c < 3; ++c) out.m[3][c] = -(a[3][0] * i[0][c] + a[3][1] * i[1][c] + a[3][2] * i[2][c]);
    return true;
}
double maxScale(const M4 &m)
{
    double s = 0.0;
    for (int r = 0; r < 3; ++r) s = std::max(s, m.m[r][0] * m.m[r][0] + m.m[r][1] * m.m[r][1] + m.m[r][2] * m.m[r][2]);
    return std::sqrt(s);
}
double dist(const V3 &a, const V3 &b)
{
    return std::sqrt((a.v[0] - b.v[0]) * (a.v[0] - b.v[0]) + (a.v[1] - b.v[1]) * (a.v[1] - b.v[1]) + (a.v[2] - b.v[2]) * (a.v[2] - b.v[2]));
}
// the smallest sphere holding both
void sphereUnion(V3 &c1, double &r1, const V3 &c2, double r2)
{
    const double d = dist(c1, c2);
    if (d + r2 <= r1) return;
    if (d + r1 <= r2) { c1 = c2; r1 = r2; return; }
    const double r = (d + r1 + r2) / 2, k = (r - r1) / d;
    for (int i = 0; i < 3; ++i) c1.v[i] += (c2.v[i] - c1.v[i]) * k;
    r1 = r;
}
struct Box { V3 mn, mx; };
// floor(x) as an int, clamped to +-1e9 first (NaN gives 0): a cast of an out-of-range double is undefined and differs between
// x86-64, arm64 and wasm, so a huge or broken coordinate must never reach one
int floorInt(double x)
{
    const double f = std::floor(x);
    return f != f ? 0 : int(std::clamp(f, -1e9, 1e9));
}
// The box's XY diagonal
double diag(const Box &b)
{
    const double dx = b.mx.v[0] - b.mn.v[0], dy = b.mx.v[1] - b.mn.v[1];
    return std::sqrt(dx * dx + dy * dy);
}
bool aabb(const std::vector<V3> &pts, Box &b)
{
    if (pts.empty()) return false;
    b.mn = b.mx = pts[0];
    for (const V3 &p : pts)
        for (int i = 0; i < 3; ++i) b.mn.v[i] = std::min(b.mn.v[i], p.v[i]), b.mx.v[i] = std::max(b.mx.v[i], p.v[i]);
    return true;
}
std::vector<V3> corners(const Box &b)
{
    std::vector<V3> out;
    for (int x = 0; x < 2; ++x)
        for (int y = 0; y < 2; ++y)
            for (int z = 0; z < 2; ++z) out.push_back({{x ? b.mx.v[0] : b.mn.v[0], y ? b.mx.v[1] : b.mn.v[1], z ? b.mx.v[2] : b.mn.v[2]}});
    return out;
}

struct PatchError : std::runtime_error { using std::runtime_error::runtime_error; };
std::string fmt(const char *f, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

// ------------------------------------------------------------------ object footprints (lvl.py hull2d, seg_in_poly)
struct P2 { double x, y; };
struct Footprint { std::vector<P2> poly; double zmin, zmax; };
// Convex hull of the XY, counter-clockwise (monotone chain)
std::vector<P2> hull2d(const std::vector<V3> &pts)
{
    std::vector<P2> p;
    for (const V3 &q : pts) p.push_back({std::round(q.v[0] * 1000.0) / 1000.0, std::round(q.v[1] * 1000.0) / 1000.0});
    std::sort(p.begin(), p.end(), [](const P2 &a, const P2 &b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    p.erase(std::unique(p.begin(), p.end(), [](const P2 &a, const P2 &b) { return a.x == b.x && a.y == b.y; }), p.end());
    if (p.size() < 3) return p;
    auto half = [](auto first, auto last) {
        std::vector<P2> out;
        for (auto it = first; it != last; ++it)
        {
            const P2 &q = *it;
            while (out.size() >= 2)
            {
                const P2 &a = out[out.size() - 2], &b = out.back();
                if ((b.x - a.x) * (q.y - a.y) - (b.y - a.y) * (q.x - a.x) > 0) break;
                out.pop_back();
            }
            out.push_back(q);
        }
        out.pop_back();
        return out;
    };
    std::vector<P2> lo = half(p.begin(), p.end()), up = half(p.rbegin(), p.rend());
    lo.insert(lo.end(), up.begin(), up.end());
    return lo;
}
// The part [t0, t1] of the segment a->b (XY) inside the counter-clockwise convex polygon grown by `margin` (each edge pushed out)
bool segInPoly(const V3 &a, const V3 &b, const std::vector<P2> &poly, double margin, double &t0, double &t1)
{
    if (poly.size() < 3) return false;
    t0 = 0.0, t1 = 1.0;
    const double dx = b.v[0] - a.v[0], dy = b.v[1] - a.v[1];
    for (size_t i = 0; i < poly.size(); ++i)
    {
        const P2 &p = poly[i], &q = poly[(i + 1) % poly.size()];
        double nx = q.y - p.y, ny = p.x - q.x;
        const double ln = std::sqrt(nx * nx + ny * ny);
        if (ln < 1e-9) continue;
        nx /= ln, ny /= ln;
        const double f = nx * (a.v[0] - p.x) + ny * (a.v[1] - p.y) - margin, g = nx * dx + ny * dy;   // inside while f + t*g <= 0
        if (std::fabs(g) < 1e-12)
        {
            if (f > 0) return false;
            continue;
        }
        const double t = -f / g;
        if (g > 0) t1 = std::min(t1, t);
        else t0 = std::max(t0, t);
        if (t0 >= t1) return false;
    }
    return true;
}

// ------------------------------------------------------------------ the stage in RAM
struct Stage
{
    uint8_t *ram;
    uint32_t hi = kNgpCeiling, arenaTop = kArena;
    std::vector<uint32_t> roots;
    std::unordered_map<uint32_t, std::vector<uint32_t>> parents;
    std::unordered_set<uint32_t> inTree;
    uint32_t grid = 0;
    int cols = 0, rows = 0;
    double cell = 200.0, minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    std::map<uint32_t, std::set<int>> cells;   // path -> the cells it is listed in
    std::vector<uint32_t> freeNodes;
    std::map<std::string, int> stats;
    std::vector<std::string> log, pathLines;
    std::vector<Footprint> footprints;   // each solid box in its new place, to cut the traffic and pedestrian nets
    std::map<uint32_t, size_t> fpIndex;  // path -> its place in footprints (a path redone again, by a scale after a move, replaces its box)
    std::map<std::pair<uint32_t, double>, uint32_t> leafCache;   // (leaf, scale) -> the scaled clone, for the entry being applied
    bool shallow = false;
    std::vector<uint32_t> wraps;           // the copies' GROUPs: child 0 is the original, the others its copies
    std::array<int64_t, 3> interBefore{};  // Interactives before the patch (load + 1, debris pickups, spare)
    int64_t interUsed = 0;
    uint32_t mgr = 0;                                    // the stage's ANIM_MGR root (animationSetGlobal reads its list after the hook)
    std::map<uint32_t, std::set<uint32_t>> id2Used;      // id1 -> id2 of the CHAR_INSTANCEs registered and cloned
    std::vector<uint32_t> animAdded;                     // cloned CHAR_INSTANCEs not in the ANIM_MGR yet
    std::vector<uint32_t> hpNodes;                       // the DESTRUCTIBLEs "hp" changed (WOTM_LEVELPATCH_HP checks their health in the game)

    uint32_t u32(uint32_t a) const { uint32_t v; std::memcpy(&v, ram + (a & kRamMask), 4); return v; }
    uint16_t u16(uint32_t a) const { uint16_t v; std::memcpy(&v, ram + (a & kRamMask), 2); return v; }
    int16_t s16(uint32_t a) const { return int16_t(u16(a)); }
    uint8_t u8(uint32_t a) const { return ram[a & kRamMask]; }
    double f32(uint32_t a) const { float v; std::memcpy(&v, ram + (a & kRamMask), 4); return v; }
    void w32(uint32_t a, uint32_t v) { guestmem::put<uint32_t>(ram, a & kRamMask, v); }
    void w16(uint32_t a, uint16_t v) { guestmem::put<uint16_t>(ram, a & kRamMask, v); }
    void wf32(uint32_t a, double v) { guestmem::put<float>(ram, a & kRamMask, float(v)); }
    void copyBytes(uint32_t dst, uint32_t src, uint32_t n) { guestmem::move(ram, dst & kRamMask, src & kRamMask, n); }
    bool ok(uint32_t a, uint32_t n = 4) const { return (a >= kBase && a + n <= hi) || (a >= kArena && a + n <= arenaTop); }
    uint32_t op(uint32_t n) const { return u32(n) & 63; }
    uint32_t ident(uint32_t n) const { return u32(n) >> 18; }
    void setPtr(uint32_t slot, uint32_t target) { w32(slot, (u32(slot) & ~kMask) | target); }

    uint32_t alloc(uint32_t size, uint32_t align = 4)
    {
        const uint32_t a = (arenaTop + align - 1) & ~(align - 1);
        if (a + size > kArenaEnd) throw PatchError("the 4 MB arena is full");
        guestmem::fill(ram, arenaTop, 0, a + size - arenaTop);   // the alignment gap too: every byte under the top is the same on every peer
        arenaTop = a + size;
        stats["arena bytes"] = int(arenaTop - kArena);
        return a;
    }
    // Gives back what the arena took since its top was `top` (an entry refused after its first allocation)
    void rollback(uint32_t top)
    {
        arenaTop = top;
        stats["arena bytes"] = int(arenaTop - kArena);
    }

    // Child pointers the way dbsTraverse goes down, plus the DESTRUCTIBLE's states and the CONTROL's two children (lvl.py child_slots)
    std::vector<uint32_t> childSlots(uint32_t n) const
    {
        std::vector<uint32_t> out;
        if (!ok(n, 16)) return out;
        uint32_t off = 0, cnt = 0;
        switch (op(n))
        {
        case GROUP: off = 0x20, cnt = u16(n + 8); break;
        case TRANSLATE: off = 0x1C, cnt = u32(n + 8); break;
        case ROTATE: off = 0x50, cnt = u32(n + 8); break;
        case SCALE: off = 0x2C, cnt = u32(n + 8); break;
        case SWITCH: off = 0xC, cnt = u8(n + 0xB); break;
        case SKEL_BONE: off = 0xC, cnt = u32(n + 4); break;
        case CHAR_INSTANCE: off = 0x2C, cnt = u32(n + 0x28); break;
        case ANIM_XFORM: off = 0xCC, cnt = u32(n + 4); break;
        case ANIM_SCALE: off = 0x60, cnt = u32(n + 4); break;
        case LOD:
            for (uint32_t k = 0; k < std::min<uint32_t>(u32(n + 4), 16); ++k) out.push_back(n + 0x28 + 16 * k);
            return out;
        case CONTROL: return {n + 4, n + 8};
        case ACTION_DATA: return {n + 4};
        case INTERACTIVE: return {n + 0xC};
        case DESTRUCTIBLE:
            for (uint32_t k = 0; k < std::min<uint32_t>(u16(n + 0xA), 64); ++k) out.push_back(n + 0xC + 12 * k);
            return out;
        default: return out;
        }
        for (uint32_t k = 0; k < std::min<uint32_t>(cnt, 8192); ++k) out.push_back(n + off + 4 * k);
        return out;
    }
    std::vector<uint32_t> children(uint32_t n) const
    {
        std::vector<uint32_t> out;
        for (uint32_t s : childSlots(n))
            if (ok(s))
                if (const uint32_t c = u32(s) & kMask; c && ok(c)) out.push_back(c);
        return out;
    }

    bool load()
    {
        const uint32_t n = u32(kBase);
        if (n == 0 || n > 4096) return false;
        for (uint32_t i = 0; i < n; ++i)
            if (const uint32_t r = u32(kBase + 4 + 4 * i) & kMask; ok(r)) roots.push_back(r);
        for (uint32_t r : roots)
        {
            if (op(r) == COLL_GRID) grid = r;
            if (op(r) == ANIM_MGR && !mgr) mgr = r;
        }
        if (!grid) return false;
        cols = s16(grid + 4), rows = s16(grid + 6);
        cell = f32(grid + 8), minX = f32(grid + 0xC), minY = f32(grid + 0x10), maxX = f32(grid + 0x14), maxY = f32(grid + 0x18);
        if (cols <= 0 || rows <= 0 || cols * rows > 65536 || !(cell > 0.0 && std::isfinite(cell))) return false;
        // end of the image: the grid closes the collision block (FORMATS.md, "Stage collision") and only the ANIM_MGR root comes after it
        hi = grid + 0x20 + 4 * uint32_t(cols * rows);
        for (uint32_t r : roots) hi = std::max(hi, r + 0x400);
        for (uint32_t ci : instances()) id2Used[ident(ci)].insert((u32(ci) >> 7) & kId2Max);
        for (uint32_t r : roots)
        {
            std::vector<uint32_t> stack{r};
            while (!stack.empty())
            {
                const uint32_t x = stack.back();
                stack.pop_back();
                if (!inTree.insert(x).second) continue;
                for (uint32_t c : children(x))
                {
                    parents[c].push_back(x);
                    stack.push_back(c);
                }
            }
        }
        for (int i = 0; i < cols * rows; ++i)
        {
            uint32_t ln = u32(grid + 0x20 + 4 * i) & kMask;
            for (int guard = 0; ln && ok(ln, 8) && guard < 100000; ++guard)
            {
                cells[u32(ln + 4) & kMask].insert(i);
                ln = u32(ln) & kMask;
            }
        }
        return true;
    }

    uint32_t parentOf(uint32_t n) const
    {
        const auto it = parents.find(n);
        return it == parents.end() || it->second.empty() ? 0 : it->second[0];
    }
    std::vector<uint32_t> chain(uint32_t n) const
    {
        std::vector<uint32_t> out{n};
        std::unordered_set<uint32_t> seen{n};
        while (const uint32_t p = parentOf(out.back()))
        {
            if (!seen.insert(p).second) break;
            out.push_back(p);
        }
        std::reverse(out.begin(), out.end());
        return out;
    }
    std::unordered_set<uint32_t> subtree(uint32_t n) const
    {
        std::unordered_set<uint32_t> seen;
        std::vector<uint32_t> stack{n};
        while (!stack.empty())
        {
            const uint32_t x = stack.back();
            stack.pop_back();
            if (!seen.insert(x).second) continue;
            for (uint32_t c : children(x)) stack.push_back(c);
        }
        return seen;
    }
    bool local(uint32_t n, bool withScale, M4 &m) const
    {
        switch (op(n))
        {
        case TRANSLATE: m = translateM(f32(n + 0x10), f32(n + 0x14), f32(n + 0x18)); return true;
        case ROTATE:
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c) m.m[r][c] = f32(n + 0x10 + 16 * r + 4 * c);
            return true;
        case SCALE:
            m = translateM(f32(n + 0x10), f32(n + 0x14), f32(n + 0x18));
            if (withScale)
            {
                M4 s = identM();
                for (int i = 0; i < 3; ++i) s.m[i][i] = f32(n + 0x20 + 4 * i);
                m = mul(s, m);
            }
            return true;
        default: return false;
        }
    }
    M4 chainMatrix(const std::vector<uint32_t> &nodes, size_t count, bool withScale) const
    {
        M4 m = identM(), l;
        for (size_t i = 0; i < count && i < nodes.size(); ++i)
            if (local(nodes[i], withScale, l)) m = mul(l, m);
        return m;
    }
    M4 world(uint32_t n, bool withScale = true) const { const auto c = chain(n); return chainMatrix(c, c.size(), withScale); }
    M4 above(uint32_t n) const { const auto c = chain(n); return chainMatrix(c, c.size() - 1, true); }

    // ------------------------------------------------------------------ collision
    struct Path { uint32_t addr = 0; Box box{}; int len = 0; std::vector<uint32_t> nodes; };
    Path path(uint32_t a) const
    {
        Path p;
        p.addr = a;
        for (int i = 0; i < 3; ++i) p.box.mn.v[i] = f32(a + 4 * i), p.box.mx.v[i] = f32(a + 0xC + 4 * i);
        p.len = std::clamp(int32_t(u32(a + 0x1C)), 0, 256);   // the length every use reads, so a copy never allocates past its nodes
        for (int k = 0; k < p.len; ++k) p.nodes.push_back(u32(a + 0x24 + 4 * k) & kMask);
        return p;
    }
    std::vector<uint32_t> pathsThrough(uint32_t n) const
    {
        std::vector<uint32_t> out;
        for (const auto &[a, c] : cells)
        {
            const Path p = path(a);
            if (std::find(p.nodes.begin(), p.nodes.end(), n) != p.nodes.end()) out.push_back(a);
        }
        return out;
    }

    // Corners of the hull {p: n.p <= d} (sign +1) or {n.p + d <= 0} (sign -1) by intersecting planes three at a time (lvl.py _hull_corners)
    static std::vector<V3> hullCorners(std::vector<std::array<double, 4>> pl, int sign)
    {
        if (sign < 0)
            for (auto &q : pl) q[3] = -q[3];
        std::vector<V3> out;
        for (size_t i = 0; i < pl.size(); ++i)
            for (size_t j = i + 1; j < pl.size(); ++j)
                for (size_t k = j + 1; k < pl.size(); ++k)
                {
                    const auto &a = pl[i], &b = pl[j], &c = pl[k];
                    const double det = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
                    if (std::fabs(det) < 1e-9) continue;
                    const double dx = a[3] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[3] * c[2] - b[2] * c[3]) + a[2] * (b[3] * c[1] - b[1] * c[3]);
                    const double dy = a[0] * (b[3] * c[2] - b[2] * c[3]) - a[3] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[3] - b[3] * c[0]);
                    const double dz = a[0] * (b[1] * c[3] - b[3] * c[1]) - a[1] * (b[0] * c[3] - b[3] * c[0]) + a[3] * (b[0] * c[1] - b[1] * c[0]);
                    const V3 p{{dx / det, dy / det, dz / det}};
                    bool in = true;
                    for (const auto &q : pl)
                        if (q[0] * p.v[0] + q[1] * p.v[1] + q[2] * p.v[2] > q[3] + 1e-2 * std::max(1.0, std::fabs(q[3]))) { in = false; break; }
                    if (in) out.push_back(p);
                }
        return out;
    }
    // Local points that bound the leaf: the hull's corners (COLL_VOL) or the vertices the triangles use (POLY_COLL); a COLL_TRIG is a
    // BSP with no vertices (lvl.py leaf_points)
    std::vector<V3> leafPoints(uint32_t leaf) const
    {
        std::vector<V3> pts;
        if (op(leaf) == COLL_VOL)
        {
            const int n = s16(leaf + 4);
            if (n > 40 || !ok(leaf + 0x20, 16 * uint32_t(std::max(n, 0)))) return pts;
            std::vector<std::array<double, 4>> pl;
            for (int k = 0; k < std::max(n, 0); ++k)
                pl.push_back({f32(leaf + 0x20 + 16 * k), f32(leaf + 0x24 + 16 * k), f32(leaf + 0x28 + 16 * k), f32(leaf + 0x2C + 16 * k)});
            const double cx = f32(leaf + 0x10), cy = f32(leaf + 0x14), cz = f32(leaf + 0x18);
            int pos = 0, neg = 0;
            for (const auto &q : pl)
            {
                pos += q[0] * cx + q[1] * cy + q[2] * cz <= q[3] + 1e-3;
                neg += q[0] * cx + q[1] * cy + q[2] * cz + q[3] <= 1e-3;
            }
            return hullCorners(pl, pos >= neg ? 1 : -1);
        }
        if (op(leaf) == POLY_COLL)
            for (uint32_t k = 0; k < std::min<uint32_t>(u32(leaf + 4), 256); ++k)
            {
                const uint32_t o = u32(leaf + 8 + 4 * k) & kMask;
                if (!ok(o, 0x18)) return {};
                const uint32_t vp = u32(o) & kMask, npol = u16(o + 4), nbox = u16(o + 6), polys = o + 0x18 + 14 * nbox;
                if (!ok(polys, 8 * npol)) return {};
                std::set<uint32_t> used;
                for (uint32_t i = 0; i < npol; ++i)
                    for (uint32_t j = 0; j < 3; ++j) used.insert(u8(polys + 8 * i + j));
                for (uint32_t v : used)
                {
                    if (!ok(vp + 12 * v, 12)) return {};
                    pts.push_back({{f32(vp + 12 * v), f32(vp + 12 * v + 4), f32(vp + 12 * v + 8)}});
                }
            }
        return pts;
    }
    // The path's box by the disc's rule: the 8 corners of the leaf's local box taken to the world by the path's TRANSLATE/ROTATE nodes,
    // without SCALE (lvl.py path_corners); false for animated paths and leaves with no points
    bool pathCorners(const Path &p, std::vector<V3> &w) const
    {
        if (p.nodes.empty()) return false;
        for (uint32_t n : p.nodes)
            if (op(n) == ANIM_XFORM || op(n) == CHAR_INSTANCE) return false;
        Box lb;
        if (!aabb(leafPoints(p.nodes.back()), lb)) return false;
        const M4 m = chainMatrix(p.nodes, p.nodes.size() - 1, false);
        w.clear();
        for (const V3 &c : corners(lb)) w.push_back(xform(m, c));
        return true;
    }
    bool pathBox(const Path &p, Box &out) const
    {
        std::vector<V3> w;
        return pathCorners(p, w) && aabb(w, out);
    }
    std::set<int> cellsFor(const Box &b) const
    {
        const int c0 = std::max(0, floorInt((b.mn.v[0] - minX) / cell)), c1 = std::min(cols - 1, floorInt((b.mx.v[0] - minX) / cell));
        const int r0 = std::max(0, floorInt((b.mn.v[1] - minY) / cell)), r1 = std::min(rows - 1, floorInt((b.mx.v[1] - minY) / cell));
        std::set<int> out;
        for (int r = r0; r <= r1; ++r)
            for (int c = c0; c <= c1; ++c) out.insert(r * cols + c);
        return out;
    }
    uint32_t head(int c) const { return grid + 0x20 + 4 * uint32_t(c); }
    void unlink(int c, uint32_t pa)
    {
        uint32_t slot = head(c), ln = u32(slot) & kMask;
        for (int guard = 0; ln && guard < 100000; ++guard)
        {
            if ((u32(ln + 4) & kMask) == pa)
            {
                w32(slot, u32(ln));
                freeNodes.push_back(ln);
                return;
            }
            slot = ln, ln = u32(ln) & kMask;
        }
        throw PatchError(fmt("path %07x missing from cell %d", pa, c));
    }
    void link(int c, uint32_t pa)
    {
        uint32_t ln;
        if (!freeNodes.empty())
            ln = freeNodes.back(), freeNodes.pop_back();
        else
            ln = alloc(8), ++stats["new list nodes"];
        w32(ln, u32(head(c)));
        w32(ln + 4, pa);
        w32(head(c), ln);
    }
    void setCells(uint32_t pa, const std::set<int> &now)
    {
        const std::set<int> old = cells.count(pa) ? cells[pa] : std::set<int>{};
        for (int c : old)
            if (!now.count(c)) unlink(c, pa);
        for (int c : now)
            if (!old.count(c)) link(c, pa);
        if (now.empty())
            cells.erase(pa);
        else
            cells[pa] = now;
    }
    // New box and cells: by the disc's rule when the leaf allows, else the old box carried by `carry`
    void redo(uint32_t pa, const M4 &carry)
    {
        const Path p = path(pa);
        Box bb;
        const char *how = "rule";
        std::vector<V3> w;
        if (!pathCorners(p, w))
        {
            w.clear();
            for (const V3 &c : corners(p.box)) w.push_back(xform(carry, c));
            how = "carried";
        }
        aabb(w, bb);
        if (!(u32(pa + 0x20) & 1))
        {
            const Footprint fp{hull2d(w), bb.mn.v[2], bb.mx.v[2]};
            if (const auto it = fpIndex.find(pa); it != fpIndex.end())
                footprints[it->second] = fp;
            else
                fpIndex[pa] = footprints.size(), footprints.push_back(fp);
        }
        for (int i = 0; i < 3; ++i) wf32(pa + 4 * i, bb.mn.v[i]), wf32(pa + 0xC + 4 * i, bb.mx.v[i]);
        const std::set<int> cs = cellsFor(bb);
        setCells(pa, cs);
        ++stats["paths redone"];
        pathLines.push_back(fmt("path %07x  box (%.1f %.1f %.1f)-(%.1f %.1f %.1f)  %zu cells  %s", pa, bb.mn.v[0], bb.mn.v[1],
                                bb.mn.v[2], bb.mx.v[0], bb.mx.v[1], bb.mx.v[2], cs.size(), how));
    }

    // ------------------------------------------------------------------ drawing spheres
    // Local sphere of what hangs from the handle: the first GROUPs below it, through INTERACTIVE_STATE and DESTRUCTIBLE
    bool objSphere(uint32_t h, V3 &c, double &r) const
    {
        std::vector<uint32_t> stack = children(h);
        bool any = false;
        while (!stack.empty())
        {
            const uint32_t x = stack.back();
            stack.pop_back();
            const uint32_t o = op(x);
            if (o == GROUP)
            {
                const V3 cc{{f32(x + 0x10), f32(x + 0x14), f32(x + 0x18)}};
                if (!any) c = cc, r = f32(x + 0x1C), any = true;
                else sphereUnion(c, r, cc, f32(x + 0x1C));
            }
            else if (o == INTERACTIVE || o == DESTRUCTIBLE)
                for (uint32_t k : children(x)) stack.push_back(k);
            else if (o != NUL)
                return false;
        }
        return any;
    }
    // The drawing skips a GROUP whose sphere leaves the view (Scene::outOfView): the spheres of the GROUPs above h grow to cover what
    // hangs from it. `scale` is the SCALE the patch will put below h (what hangs from it gets that many times bigger)
    void growSpheres(uint32_t h, const V3 &oldPos, double scale = 1.0)
    {
        const M4 w = world(h);
        const std::vector<uint32_t> ch = chain(h);
        std::vector<uint32_t> groups;
        for (size_t i = 0; i + 1 < ch.size(); ++i)
            if (op(ch[i]) == GROUP) groups.push_back(ch[i]);
        if (groups.empty()) return;
        V3 co, lc;
        double ro, lr;
        if (objSphere(h, lc, lr))
            co = xform(w, {{lc.v[0] * scale, lc.v[1] * scale, lc.v[2] * scale}}), ro = lr * scale * maxScale(w);
        else
        {   // nothing to measure: the nearest GROUP's sphere, carried from the old place
            const uint32_t g = groups.back();
            const M4 m = above(g);
            const V3 cw = xform(m, {{f32(g + 0x10), f32(g + 0x14), f32(g + 0x18)}});
            co = {{w.m[3][0], w.m[3][1], w.m[3][2]}};
            ro = (f32(g + 0x1C) * maxScale(m) + dist(cw, oldPos)) * std::max(scale, 1.0);
        }
        for (uint32_t g : groups)
        {
            const M4 m = above(g);
            const double k = maxScale(m);
            V3 c = xform(m, {{f32(g + 0x10), f32(g + 0x14), f32(g + 0x18)}});
            double r = f32(g + 0x1C) * k;
            const double rw = r;
            sphereUnion(c, r, co, ro);
            M4 inv;
            if (r <= rw + 1e-3 || !invAffine(m, inv)) continue;
            const V3 l = xform(inv, c);
            const double rl = r / k + 0.5;
            for (int i = 0; i < 3; ++i) wf32(g + 0x10 + 4 * i, l.v[i]);
            wf32(g + 0x1C, rl);
            wf32(g + 0xC, rl * rl);
            ++stats["spheres grown"];
        }
    }

    // ------------------------------------------------------------------ handles
    // Puts `nw` where `old` was: in the parent's child list and in each collision path
    void replace(uint32_t old, uint32_t nw)
    {
        for (uint32_t pa : pathsThrough(old))
            for (int k = 0; k < path(pa).len; ++k)
                if ((u32(pa + 0x24 + 4 * k) & kMask) == old) setPtr(pa + 0x24 + 4 * k, nw);
        const uint32_t p = parentOf(old);
        for (uint32_t s : childSlots(p))
            if ((u32(s) & kMask) == old) setPtr(s, nw);
        parents[nw] = parents[old];
        parents[old].clear();
        for (uint32_t c : children(nw))
            for (uint32_t &x : parents[c])
                if (x == old) x = nw;
    }
    // A ROTATE in place of the TRANSLATE h (same children, no rotation), so the object can turn
    uint32_t toRotate(uint32_t h)
    {
        if (u32(h + 0xC)) throw PatchError(fmt("TRANSLATE %07x has action data (+0xC): it cannot become a ROTATE", h));
        const uint32_t n = u32(h + 8);
        const uint32_t r = alloc(0x50 + 4 * n, 16);
        w32(r, (u32(h) & ~63u) | ROTATE);
        w32(r + 4, u32(h + 4));
        w32(r + 8, n);
        for (int row = 0; row < 4; ++row)
            for (int c = 0; c < 4; ++c) wf32(r + 0x10 + 16 * row + 4 * c, row == c ? 1.0 : 0.0);
        for (int i = 0; i < 3; ++i) wf32(r + 0x40 + 4 * i, f32(h + 0x10 + 4 * i));
        for (uint32_t k = 0; k < n; ++k) w32(r + 0x50 + 4 * k, u32(h + 0x1C + 4 * k));
        replace(h, r);
        ++stats["TRANSLATE to ROTATE"];
        return r;
    }
    // Writes handle h so that it sits at world position `pos` with heading `heading` (degrees; NaN = keep). Returns the handle: a
    // new ROTATE when a TRANSLATE has to turn.
    uint32_t place(uint32_t h, const V3 &pos, double heading)
    {
        const M4 p = above(h), w = world(h);
        uint32_t o = op(h);
        double R[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        if (o == ROTATE)
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) R[r][c] = f32(h + 0x10 + 16 * r + 4 * c);
        double delta = std::isnan(heading) ? 0.0 : heading - detmath::atan2(w.m[0][1], w.m[0][0]) * 180.0 / kPi;
        delta = std::fmod(std::fmod(delta + 180.0, 360.0) + 360.0, 360.0) - 180.0;
        if (std::fabs(delta) > 1e-3)
        {
            const double cs = detmath::cos(delta * kPi / 180.0), sn = detmath::sin(delta * kPi / 180.0);
            for (auto &r : R)
            {
                const double x = r[0], y = r[1];
                r[0] = x * cs - y * sn, r[1] = x * sn + y * cs;
            }
            if (o == TRANSLATE) h = toRotate(h), o = ROTATE;
        }
        M4 inv;
        if (!invAffine(p, inv)) throw PatchError(fmt("the matrix above %07x has no inverse", h));
        const V3 t = xform(inv, pos);
        if (o == TRANSLATE)
            for (int i = 0; i < 3; ++i) wf32(h + 0x10 + 4 * i, t.v[i]);
        else
        {
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) wf32(h + 0x10 + 16 * r + 4 * c, R[r][c]);
            for (int i = 0; i < 3; ++i) wf32(h + 0x40 + 4 * i, t.v[i]);
        }
        return h;
    }
    static V3 pos3(const M4 &m) { return {{m.m[3][0], m.m[3][1], m.m[3][2]}}; }
    M4 carryFrom(const M4 &before, uint32_t h) const
    {
        M4 inv;
        if (!invAffine(before, inv)) throw PatchError("the handle's matrix has no inverse");
        return mul(inv, world(h, false));
    }

    // ------------------------------------------------------------------ edits
    uint32_t move(uint32_t h, const V3 &pos, double heading)   // returns the handle: a new ROTATE when a TRANSLATE turns
    {
        const M4 before = world(h, false);
        const V3 oldPos = pos3(world(h));
        h = place(h, pos, heading);
        const M4 carry = carryFrom(before, h);
        for (uint32_t pa : pathsThrough(h)) redo(pa, carry);
        growSpheres(h, oldPos);
        ++stats["moved"];
        return h;
    }
    void erase(uint32_t h)
    {
        for (uint32_t pa : pathsThrough(h)) setCells(pa, {}), ++stats["paths removed"];
        w32(h, (u32(h) & ~63u) | NUL);
        ++stats["deleted"];
    }
    // The nodes dbsTraverse reaches from the roots it walks (dbProcInteractive registers only those)
    std::unordered_set<uint32_t> reached() const
    {
        std::unordered_set<uint32_t> seen;
        std::vector<uint32_t> stack;
        for (uint32_t r : roots)
            if (op(r) != ANIM_MGR && seen.insert(r).second) stack.push_back(r);
        while (!stack.empty())
        {
            const uint32_t x = stack.back();
            stack.pop_back();
            for (uint32_t c : travKids(x))
                if (seen.insert(c).second) stack.push_back(c);
        }
        return seen;
    }
    // After the deletes: a DOMINO whose target dbsTraverse no longer reaches would call ChangeState on Interactives 0 (NULL: the
    // target's id2 stays 0); its type becomes kDominoOff, in place
    void cutIncoming()
    {
        const std::unordered_set<uint32_t> seen = reached();
        std::unordered_set<uint32_t> done;
        for (uint32_t n : seen)
            if (op(n) == DESTRUCTIBLE)
                for (const ActBlock &b : actBlocks(n))
                    if (b.type == 8 && !done.count(b.a) && !seen.count(u32(b.a + 0xC) & kMask))
                    {
                        done.insert(b.a);
                        w16(b.a, kDominoOff);
                        ++stats["incoming dominoes cut"];
                    }
    }
    // "hp" and "traffic" of the entry or the copy (lvl.py LevelPatch.extras_of/set_extras, same rule); -1: the entry does not say
    struct Extras { int hp = -1, traffic = -1; };
    struct Place { V3 pos; double heading; Extras ex; double scale = std::nan(""); };
    // The DESTRUCTIBLEs of handle h's own object: the descent stops at each one, so a destructible inside a state of another (a
    // rooftop sign that breaks on its own) keeps the hit points it has
    std::vector<uint32_t> hpTargets(uint32_t h) const
    {
        std::vector<uint32_t> out, stack{h};
        std::unordered_set<uint32_t> seen;
        while (!stack.empty())
        {
            const uint32_t x = stack.back();
            stack.pop_back();
            if (!seen.insert(x).second) continue;
            if (op(x) == DESTRUCTIBLE) out.push_back(x);
            else for (uint32_t c : children(x)) stack.push_back(c);
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    // The pickup id GROUPs below h that can become a car in traffic (createPickup: types 2, 3, 15 and 26)
    std::vector<uint32_t> trafficTargets(uint32_t h) const
    {
        std::vector<uint32_t> out;
        for (uint32_t x : subtree(h))
        {
            const uint32_t t = ident(x) - kPickupBase;
            if (op(x) == GROUP && (t == 2 || t == 3 || t == 15 || t == 26)) out.push_back(x);
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    Extras extrasOf(const json::Value &e, uint32_t h, const char *where) const
    {
        Extras x;
        if (const json::Value *v = e.get("hp"); v && v->type != json::Value::Null)
        {
            if (v->type != json::Value::Int || v->asNum() != std::floor(v->asNum()) || v->asNum() < 1 || v->asNum() > kHpMax)
                throw PatchError(fmt("%s: \"hp\" is a whole number from 1 to %u", where, kHpMax));
            if (hpTargets(h).empty()) throw PatchError(fmt("%s: handle %07x has no destructible: \"hp\" is for buildings", where, h));
            x.hp = int(v->asNum());
        }
        if (const json::Value *v = e.get("traffic"); v && v->type != json::Value::Null)
        {
            if (v->type != json::Value::Bool) throw PatchError(fmt("%s: \"traffic\" is true or false", where));
            if (trafficTargets(h).empty())
                throw PatchError(fmt("%s: handle %07x is not a car pickup (types 2, 3, 15, 26): \"traffic\" is for those", where, h));
            x.traffic = v->b ? 1 : 0;
        }
        return x;
    }
    // Hit point class 0 on each destructible of h: `hp` points and the minimum damage it already had (class 1 none, 2 and over 5, class
    // 0 its own): only the number changes. Class 0 leaves bit 3 of the Interactive's flags set (AddDestruct clears it for class 1),
    // which is what lets a thrown monster hurt the building
    void setExtras(uint32_t h, const Extras &x)
    {
        if (x.hp >= 0)
        {
            const std::vector<uint32_t> ds = hpTargets(h);
            for (uint32_t d : ds)
            {
                const uint32_t cls = u16(d + 4);
                w16(d + 8, uint16_t(cls == 0 ? u16(d + 8) : cls == 1 ? 0 : kHpMinDamage));
                w16(d + 4, 0), w16(d + 6, uint16_t(x.hp));
                hpNodes.push_back(d);
            }
            stats["hit points set"] += int(ds.size());
        }
        if (x.traffic >= 0)
        {   // bit 0 of the id GROUP's id2 (bit 7 of the first word): a car in traffic or parked
            const std::vector<uint32_t> gs = trafficTargets(h);
            for (uint32_t g : gs) w32(g, (u32(g) & ~0x80u) | (x.traffic ? 0x80u : 0u));
            stats["traffic set"] += int(gs.size());
        }
    }
    // ------------------------------------------------------------------ scale (lvl.py LevelPatch.scale_plan and on, same rule and order)
    // "scale" of the entry or the copy: the object grows about its handle. The drawing gets a uniform SCALE under the handle; the
    // collision knows no SCALE, so each path points to a leaf with the numbers already multiplied (COLL_VOL: d, the sphere's center and
    // radius; POLY_COLL: vertices and bboxOrigin times k, bboxScale over k, because hdSphereVsPolyCollis quantizes (p - origin) * scale).
    // Valid only with nothing between the handle and the leaf that moves the part (TRANSLATE, ROTATE, animation), on a leaf of
    // triangles or planes, and outside a pickup (a monster picks it up and carries it)
    static constexpr double kScaleMin = 0.1, kScaleMax = 8.0;
    static bool scaleBlocker(uint32_t o)
    {
        return o == TRANSLATE || o == ROTATE || o == SCALE || o == ANIM_XFORM || o == CHAR_INSTANCE || o == SKEL_BONE || o == ANIM_SCALE;
    }
    std::vector<uint32_t> scalePlan(uint32_t h, const char *where) const
    {
        for (uint32_t c : children(h))
            if (op(c) == GROUP && ident(c) >= kPickupLo && ident(c) < kPickupHi)
                throw PatchError(fmt("%s: handle %07x: it is a pickup (a monster picks it up and carries it), so \"scale\" cannot scale it", where, h));
        std::vector<uint32_t> paths = pathsThrough(h);
        for (uint32_t pa : paths)
        {
            const Path p = path(pa);
            const auto it = std::find(p.nodes.begin(), p.nodes.end(), h);
            for (auto q = it + 1; q + 1 < p.nodes.end(); ++q)
                if (scaleBlocker(op(*q)))
                    throw PatchError(fmt("%s: handle %07x: a collision path of it goes through a %s (%07x) below the handle, a part that moves on its "
                                         "own, so \"scale\" cannot scale it", where, h, opName(op(*q)), *q));
            if (op(p.nodes.back()) != COLL_VOL && op(p.nodes.back()) != POLY_COLL)
                throw PatchError(fmt("%s: handle %07x: its collision has a %s (a camera trigger), so \"scale\" cannot scale it", where, h,
                                     opName(op(p.nodes.back()))));
        }
        return paths;
    }
    // NaN when the item says no "scale"
    double scaleOf(const json::Value &e, uint32_t h, const char *where) const
    {
        const json::Value *v = e.get("scale");
        if (!v || v->type == json::Value::Null) return std::nan("");
        if (v->type != json::Value::Int || !(v->asNum() >= kScaleMin && v->asNum() <= kScaleMax))
            throw PatchError(fmt("%s: \"scale\" is a number from %g to %g", where, kScaleMin, kScaleMax));
        scalePlan(h, where);
        return v->asNum();
    }
    // Vertices of object ob's pool that the triangles read (the largest index + 1)
    uint32_t poolCount(uint32_t ob) const
    {
        const uint32_t polys = ob + 0x18 + 14 * u16(ob + 6), n = u16(ob + 4);
        uint32_t m = 0;
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t j = 0; j < 3; ++j) m = std::max<uint32_t>(m, u8(polys + 8 * i + j) + 1u);
        return m;
    }
    int64_t leafCloneCost(uint32_t leaf) const
    {
        if (op(leaf) == COLL_VOL) return 0x20 + 16 * int64_t(std::max<int>(s16(leaf + 4), 0)) + 15;
        const uint32_t n = std::min<uint32_t>(u32(leaf + 4), 256);
        int64_t c = 8 + 4 * int64_t(n) + 15;
        for (uint32_t k = 0; k < n; ++k)
        {
            const uint32_t ob = u32(leaf + 8 + 4 * k) & kMask;
            c += 0x18 + 14 * int64_t(u16(ob + 6)) + 8 * int64_t(u16(ob + 4)) + 15 + 12 * int64_t(poolCount(ob)) + 15;
        }
        return c;
    }
    // The most that scaling h takes from the arena: the SCALE, one clone of each leaf and list nodes for the cells of the bigger boxes
    int64_t scaleCost(uint32_t h, double k) const
    {
        int64_t cost = 0x2C + 4 * int64_t(childSlots(h).size()) + 15;
        std::set<uint32_t> leaves;
        for (uint32_t pa : pathsThrough(h))
        {
            const Path p = path(pa);
            leaves.insert(p.nodes.back());
            const int n = std::max(0, floorInt((diag(p.box) * std::max(k, 1.0) + 2.0) / cell)) + 2;
            cost += 8 * int64_t(std::min(n, cols)) * std::min(n, rows);
        }
        for (uint32_t lf : leaves) cost += leafCloneCost(lf);
        return cost;
    }
    uint32_t scaledLeaf(uint32_t leaf, double k)
    {
        const auto key = std::make_pair(leaf, k);
        if (const auto it = leafCache.find(key); it != leafCache.end()) return it->second;
        uint32_t a;
        if (op(leaf) == COLL_VOL)
        {
            const uint32_t n = uint32_t(std::max<int>(s16(leaf + 4), 0)), size = 0x20 + 16 * n;
            a = alloc(size, 16);
            copyBytes(a, leaf, size);
            for (uint32_t off : {0x10u, 0x14u, 0x18u, 0x1Cu}) wf32(a + off, f32(leaf + off) * k);
            for (uint32_t j = 0; j < n; ++j) wf32(a + 0x2C + 16 * j, f32(leaf + 0x2C + 16 * j) * k);
        }
        else
        {
            const uint32_t n = std::min<uint32_t>(u32(leaf + 4), 256);
            a = alloc(8 + 4 * n, 16);
            copyBytes(a, leaf, 8 + 4 * n);
            for (uint32_t j = 0; j < n; ++j)
            {
                const uint32_t ob = u32(leaf + 8 + 4 * j) & kMask, size = 0x18 + 14 * uint32_t(u16(ob + 6)) + 8 * uint32_t(u16(ob + 4));
                const uint32_t nb = alloc(size, 16), pc = poolCount(ob), vp = u32(ob) & kMask, pool = alloc(12 * pc, 16);
                copyBytes(nb, ob, size);
                for (uint32_t v = 0; v < pc * 3; ++v) wf32(pool + 4 * v, f32(vp + 4 * v) * k);
                setPtr(nb, pool);
                for (uint32_t c = 0; c < 3; ++c) wf32(nb + 8 + 4 * c, f32(ob + 8 + 4 * c) * k);
                wf32(nb + 0x14, f32(ob + 0x14) / k);
                setPtr(a + 8 + 4 * j, nb);
            }
        }
        leafCache[key] = a;
        ++stats["leaves scaled"];
        return a;
    }
    // A uniform SCALE as the only child of handle h, holding its children: the drawing (and dbsTraverse, which gives the destructibles
    // the scaled matrix) grows about the handle's origin, on the object's axes
    void insertScale(uint32_t h, double k)
    {
        const std::vector<uint32_t> slots = childSlots(h), kids = children(h);
        if (slots.empty()) return;
        const uint32_t s = alloc(0x2C + 4 * uint32_t(slots.size()), 16);
        w32(s, SCALE);
        w32(s + 8, uint32_t(slots.size()));
        w32(s + 0xC, 1);   // uniform: hierScaleNode keeps the light table
        for (int i = 0; i < 3; ++i) wf32(s + 0x20 + 4 * i, k);
        for (size_t j = 0; j < slots.size(); ++j) w32(s + 0x2C + 4 * uint32_t(j), u32(slots[j]));
        w32(h + 8, 1);
        setPtr(slots[0], s);
        for (uint32_t c : kids)
            for (uint32_t &x : parents[c])
                if (x == h) x = s;
        parents[s] = {h};
        inTree.insert(s);
    }
    // Scales the object of handle h (the one move returned) by k about its origin: paths with scaled leaves and boxes and cells
    // redone, GROUPs above grown and the SCALE put under the handle
    void setScale(uint32_t h, double k)
    {
        if (std::fabs(k - 1.0) < 1e-6) return;
        for (uint32_t pa : scalePlan(h, "scale"))
        {
            const Path p = path(pa);
            setPtr(pa + 0x24 + 4 * uint32_t(p.len - 1), scaledLeaf(p.nodes.back(), k));
            redo(pa, identM());
        }
        growSpheres(h, pos3(world(h)), k);
        insertScale(h, k);
        ++stats["scaled"];
    }

    // Copy of n and of the GROUP/SWITCH/TRANSLATE/ROTATE nodes below it that have no other parent; what is shared stays shared
    uint32_t clonePrivate(uint32_t n, bool top)
    {
        uint32_t head, count;
        switch (op(n))
        {
        case GROUP: head = 0x20, count = u16(n + 8); break;
        case SWITCH: head = 0xC, count = u8(n + 0xB); break;
        case TRANSLATE: head = 0x1C, count = u32(n + 8); break;
        case ROTATE: head = 0x50, count = u32(n + 8); break;
        default: return n;
        }
        if (!top && (!parents.count(n) || parents[n].size() != 1)) return n;
        const uint32_t size = head + 4 * std::min<uint32_t>(count, 8192);
        const uint32_t a = alloc(size, 16);
        copyBytes(a, n, size);
        for (uint32_t s : childSlots(n))
            if (const uint32_t c = u32(s) & kMask; c && ok(c))
                if (const uint32_t nc = clonePrivate(c, false); nc != c) setPtr(a + (s - n), nc), parents[nc] = {a};
        ++stats["nodes cloned"];
        return a;
    }

    // ------------------------------------------------------------------ deep copy (MODS.md, "Under the hood"; lvl.py, same names)
    uint32_t arenaFree() const { return kArenaEnd - arenaTop; }
    int stat(const std::string &k) const { const auto it = stats.find(k); return it == stats.end() ? 0 : it->second; }
    // Bytes the copy clones of node n; 0 = an op of unknown size (or with more children than childSlots walks)
    uint32_t nodeSize(uint32_t n) const
    {
        switch (op(n))
        {
        case GROUP: return 0x20 + 4 * u16(n + 8);
        case TRANSLATE:
        case ROTATE:
        case SCALE:
        {
            const uint32_t k = u32(n + 8);
            return k > 8192 ? 0 : (op(n) == TRANSLATE ? 0x1C : op(n) == ROTATE ? 0x50 : 0x2C) + 4 * k;
        }
        case SWITCH: return 0xC + 4 * u8(n + 0xB);
        case LOD: return u32(n + 4) > 16 ? 0 : 0x20 + 16 * u32(n + 4);
        case CONTROL: return std::max<uint32_t>(0x30, 0x20 + 4 * u8(n + 0xC));
        case INTERACTIVE: return 16;
        case DESTRUCTIBLE: return u16(n + 0xA) > 64 ? 0 : 0xC + 12 * u16(n + 0xA);
        case PART_EMITTER: return 0xB0;
        case CHAR_INSTANCE:
        case ANIM_XFORM:
        case ANIM_SCALE:
        {
            const uint32_t k = u32(n + (op(n) == CHAR_INSTANCE ? 0x28 : 4));
            return k > 8192 ? 0 : (op(n) == CHAR_INSTANCE ? 0x2C : op(n) == ANIM_XFORM ? 0xCC : 0x60) + 4 * k;
        }
        default: return 0;
        }
    }

    // ------------------------------------------------------------------ animated parts (animation.cpp; lvl.py, same names)
    // CHAR_INSTANCEs of the stage's ANIM_MGR list, in the order animationGetHandle searches them
    std::vector<uint32_t> instances() const
    {
        std::vector<uint32_t> out;
        if (!mgr || !ok(mgr, 8)) return out;
        for (uint32_t k = 0; k < std::min<uint32_t>(u32(mgr + 4), 4096); ++k)
            if (const uint32_t ci = u32(mgr + 8 + 4 * k) & kMask; ok(ci, 0x2C)) out.push_back(ci);
        return out;
    }
    // The CHAR_INSTANCE the stage's animationGetHandle(id1, id2, anim) finds (the first with the ids and an animation of that id), or 0
    uint32_t resolveAnim(uint32_t id1, uint32_t id2, uint32_t anim) const
    {
        for (uint32_t ci : instances())
        {
            if (ident(ci) != id1 || ((u32(ci) >> 7) & kId2Max) != id2) continue;
            const uint32_t chr = u32(ci + 0x20) & kMask;
            for (uint32_t k = 0; k < std::min<uint32_t>(u16(chr), 256); ++k)
                if (ident(u32(chr + 0xC + 4 * k) & kMask) == anim) return ci;
        }
        return 0;
    }
    // The CHAR_INSTANCE the ACT_ANIM a (a stage one, not a monster one) animates, or 0
    uint32_t animTarget(uint32_t a) const
    {
        if (u16(a + 0xC) & kActAnimMonster) return 0;
        return resolveAnim(u32(a + 8), u16(a + 0xC) & kId2Max, u16(a + 0xE));
    }
    // Bytes of the own animation state of a clone of CHAR_INSTANCE ci (cloneAnimState), with each block's alignment
    int64_t animStateCost(uint32_t ci) const
    {
        const uint32_t chr = u32(ci + 0x20) & kMask, nan = u16(chr), nch = u16(chr + 2), ctx = u32(ci + 0x10) & kMask;
        int64_t c = 4 * nch + 15 + (nch >> 3) + 1 + 3 + 64 * u16(chr + 4) + 15 + 0x3C * nan + 15;
        for (uint32_t k = 0; k < nan; ++k)
            if (u32(ctx + 0x3C * k + 0x30) & kMask) c += 2 * u16((u32(ctx + 0x3C * k + 4) & kMask) + 0xC) + 3;
        return c;
    }
    // An id2 no CHAR_INSTANCE with this id1 uses, from the top down (the monsters' dupId is small)
    uint32_t freshId2(uint32_t id1)
    {
        std::set<uint32_t> &used = id2Used[id1];
        for (uint32_t v = kId2Max; v > 0; --v)
            if (used.insert(v).second) return v;
        throw PatchError(fmt("no free id2 for the CHAR_INSTANCEs with id1 %x", id1));
    }
    // Clone a of CHAR_INSTANCE n gets its own animation state: output (val, dirty, atMat), control nodes and the key cache of
    // each, copied from the disc; activeTree 0 (animationSetGlobal creates the AnimPlayer) and a new id2 (the copy's ACT_ANIM finds it by it)
    void cloneAnimState(uint32_t n, uint32_t a)
    {
        const uint32_t chr = u32(n + 0x20) & kMask, nan = u16(chr), nch = u16(chr + 2);
        auto dup = [&](uint32_t field, uint32_t size, uint32_t align) {
            const uint32_t d = alloc(size, align);
            copyBytes(d, u32(n + field) & kMask, size);
            setPtr(a + field, d);
            return d;
        };
        const uint32_t val = dup(4, 4 * nch, 16);
        dup(8, (nch >> 3) + 1, 4);
        dup(0xC, 64 * u16(chr + 4), 16);   // one matrix per ANIM_XFORM (matrixIdx)
        const uint32_t ctx = dup(0x10, 0x3C * nan, 16);
        for (uint32_t k = 0; k < nan; ++k)
            if (const uint32_t c = ctx + 0x3C * k, pk = u32(c + 0x30) & kMask; pk)
            {
                const uint32_t size = 2 * u16((u32(c + 4) & kMask) + 0xC), d = alloc(size, 4);
                copyBytes(d, pk, size);
                setPtr(c + 0x30, d);
            }
        if ((u32(n + 0x18) & kMask) == (u32(n + 4) & kMask)) setPtr(a + 0x18, val);   // animPktPtr = val on stages (no skeleton)
        w32(a + 0x24, 0);
        w32(a, (u32(a) & ~(kId2Max << 7)) | (freshId2(ident(n)) << 7));
        animAdded.push_back(a);
        ++stats["anim instances cloned"];
    }
    // A new ANIM_MGR in the arena with the old list and the cloned CHAR_INSTANCEs, in the old root's place
    void registerInstances()
    {
        if (animAdded.empty()) return;
        const uint32_t n = std::min<uint32_t>(u32(mgr + 4), 4096), m = alloc(8 + 4 * (n + uint32_t(animAdded.size())), 16);
        copyBytes(m, mgr, 8 + 4 * n);
        const uint32_t hiBits = n ? u32(mgr + 8) & ~kMask : 0;
        for (size_t k = 0; k < animAdded.size(); ++k) w32(m + 8 + 4 * (n + uint32_t(k)), hiBits | animAdded[k]);
        w32(m + 4, n + uint32_t(animAdded.size()));
        for (uint32_t i = 0; i < u32(kBase); ++i)
            if ((u32(kBase + 4 + 4 * i) & kMask) == mgr) setPtr(kBase + 4 + 4 * i, m);
        std::replace(roots.begin(), roots.end(), mgr, m);
        mgr = m;
        animAdded.clear();
    }
    // Action blocks of the DESTRUCTIBLE d's states, each once: GROUP 0, TRANSFORM 1, DEBRIS 3, the others 0x10 (ActionDispatch.cpp)
    struct ActBlock { uint32_t a, type, size; };
    void walkAct(uint32_t a, int depth, std::vector<ActBlock> &out, std::unordered_set<uint32_t> &seen) const
    {
        a &= kMask;
        if (!a || seen.count(a) || !ok(a, 8) || depth > 16) return;
        seen.insert(a);
        const uint32_t t = u16(a);
        if (t == 0)
        {
            const uint32_t n = std::min<uint32_t>(u32(a + 8), 256);
            out.push_back({a, t, 0xC + 4 * n});
            for (uint32_t k = 0; k < n; ++k) walkAct(u32(a + 0xC + 4 * k), depth + 1, out, seen);
        }
        else if (t == 1)
        {
            out.push_back({a, t, 0x50});
            walkAct(u32(a + 8), depth + 1, out, seen);
        }
        else if (t == 3)
            out.push_back({a, t, 0x10 + 0x30 * std::min<uint32_t>(u32(a + 8), 256)});
        else
            out.push_back({a, t, 0x10});
    }
    std::vector<ActBlock> actBlocks(uint32_t d) const
    {
        std::vector<ActBlock> out;
        std::unordered_set<uint32_t> seen;
        for (uint32_t k = 0; k < std::min<uint32_t>(u16(d + 0xA), 64); ++k) walkAct(u32(d + 0x10 + 12 * k), 0, out, seen);
        return out;
    }
    // Debris chunks that become a pickup when they stop (each takes an Interactive in the fight)
    int64_t debrisPickups(uint32_t d) const
    {
        int64_t n = 0;
        for (const ActBlock &b : actBlocks(d))
            if (b.type == 3)
                for (uint32_t k = 0; k < std::min<uint32_t>(u32(b.a + 8), 256); ++k) n += ((u16(b.a + 0x10 + 0x30 * k + 0xE) >> 5) & 31) != 0;
        return n;
    }
    bool registersId(uint32_t n) const { const uint32_t i = ident(n); return cbOp(op(n)) && i && !(i >= kExclLo && i < kExclHi); }
    // A node that keeps per-object state: emitter (isActivated, matrix), SWITCH (whichChild), INTERACTIVE_STATE, DESTRUCTIBLE, registered id
    bool mutableNode(uint32_t n) const
    {
        const uint32_t o = op(n);
        return o == PART_EMITTER || o == SWITCH || o == INTERACTIVE || o == DESTRUCTIBLE || registersId(n);
    }

    // Interactives dbsTraverse registers below each node (once per descent path): at load and debris pickups at worst
    struct Weight { int64_t load = 0, deb = 0; bool done = false; };
    std::vector<uint32_t> travKids(uint32_t n) const { return op(n) == ANIM_SCALE ? std::vector<uint32_t>{} : children(n); }
    struct Frame { uint32_t n; std::vector<uint32_t> ks; size_t i; uint32_t owner = 0; };   // owner: the nearest CHAR_INSTANCE above (spine)
    void weigh(uint32_t r, std::unordered_map<uint32_t, Weight> &memo) const
    {
        if (memo.count(r)) return;
        memo[r];
        std::vector<Frame> stack;
        stack.push_back({r, travKids(r), 0});
        while (!stack.empty())
        {
            Frame &top = stack.back();
            if (top.i < top.ks.size())
            {
                const uint32_t c = top.ks[top.i++];
                if (!memo.count(c))
                {
                    memo[c];
                    stack.push_back({c, travKids(c), 0});
                }
                continue;
            }
            const uint32_t n = top.n, o = op(n);
            Weight w;
            w.load = o == INTERACTIVE || (cbOp(o) && ident(n) >= kPickupLo && ident(n) < kPickupHi);
            w.deb = o == DESTRUCTIBLE ? debrisPickups(n) : 0;
            for (uint32_t c : top.ks)
                if (const Weight &k = memo[c]; k.done) w.load += k.load, w.deb += k.deb;
            w.done = true;
            memo[n] = w;
            stack.pop_back();
        }
    }
    // (taken at load with slot 0, debris pickups at worst, spare): the sum must fit in 1024
    std::array<int64_t, 3> interactives() const
    {
        std::unordered_map<uint32_t, Weight> memo;
        int64_t load = 1, deb = 0;
        for (uint32_t r : roots)
            if (op(r) != ANIM_MGR)
            {
                weigh(r, memo);
                load += memo[r].load, deb += memo[r].deb;
            }
        return {load, deb, kInteractiveSpare};
    }

    // Below a SKEL_BONE (a skeleton: skin matrices by animMatrixPtr) the copy does not clone; a destructible in there is refused
    void underBone(uint32_t h, uint32_t a, std::unordered_set<uint32_t> &seen, int &left) const
    {
        std::vector<uint32_t> stack{a};
        while (!stack.empty())
        {
            const uint32_t x = stack.back();
            stack.pop_back();
            if (!seen.insert(x).second) continue;
            if (op(x) == INTERACTIVE)
                throw PatchError(fmt("copy of %07x: destructible %07x is inside a skeleton (%s %07x)", h, x, opName(op(a)), a));
            left += op(x) == PART_EMITTER;
            for (uint32_t c : children(x)) stack.push_back(c);
        }
    }
    // CHAR_INSTANCEs of h's subtree that an ACT_ANIM of its destructibles animates
    std::unordered_set<uint32_t> animTargets(uint32_t h) const
    {
        const std::unordered_set<uint32_t> sub = subtree(h);
        std::unordered_set<uint32_t> out;
        for (uint32_t n : sub)
            if (op(n) == DESTRUCTIBLE)
                for (const ActBlock &b : actBlocks(n))
                    if (b.type == 2)
                        if (const uint32_t ci = animTarget(b.a); ci && sub.count(ci)) out.insert(ci);
        return out;
    }
    // One pass of the spine: a mutable node, a CHAR_INSTANCE an ACT_ANIM of the copy targets and, with `cis`, the ANIM_XFORM/ANIM_SCALE
    // of a CHAR_INSTANCE in `cis` (the nearest above it: the drawing uses its output) pull in the node and those above it up to h
    std::vector<uint32_t> spineWalk(uint32_t h, int &left, const std::unordered_set<uint32_t> &targets, const std::unordered_set<uint32_t> *cis) const
    {
        std::unordered_map<uint32_t, int8_t> memo;   // 0 in progress, 1 no, 2 yes
        std::unordered_set<uint32_t> seen;
        std::vector<uint32_t> order;
        std::vector<Frame> stack;
        left = 0;
        memo[h] = 0;
        stack.push_back({h, children(h), 0, 0});
        while (!stack.empty())
        {
            Frame &top = stack.back();
            if (top.i < top.ks.size())
            {
                const uint32_t c = top.ks[top.i++];
                if (!memo.count(c))
                {
                    memo[c] = 0;
                    if (op(c) == SKEL_BONE)
                    {
                        if (cis && cis->count(top.owner))
                            throw PatchError(fmt("copy of %07x: CHAR_INSTANCE %07x has a skeleton (SKEL_BONE %07x)", h, top.owner, c));
                        underBone(h, c, seen, left);
                        memo[c] = 1;
                    }
                    else
                    {
                        const uint32_t owner = op(c) == CHAR_INSTANCE ? c : top.owner;
                        stack.push_back({c, children(c), 0, owner});
                    }
                }
                continue;
            }
            const uint32_t n = top.n;
            bool need = n == h || mutableNode(n) || targets.count(n) || (cis && animStateOp(op(n)) && cis->count(top.owner));
            for (uint32_t c : top.ks) need = need || memo[c] == 2;
            stack.pop_back();
            memo[n] = need ? 2 : 1;
            if (!need) continue;
            if (!nodeSize(n)) throw PatchError(fmt("copy of %07x: %s %07x, on the way to what it clones, has no known size", h, opName(op(n)), n));
            order.push_back(n);
        }
        return order;
    }
    // What the deep copy of handle h clones, children first: h and every node of the subtree with a mutable node in it or below it. A
    // CHAR_INSTANCE goes in when an ACT_ANIM of the copy animates it or there is a mutable node below it; then its ANIM_XFORM/ANIM_SCALE go
    // in too (they keep the instance's visible, rotation and dirty bits). What hangs from a SKEL_BONE stays shared (`left` = emitters there).
    std::vector<uint32_t> spine(uint32_t h, int &left) const
    {
        const std::unordered_set<uint32_t> targets = animTargets(h);
        std::vector<uint32_t> order = spineWalk(h, left, targets, nullptr);
        std::unordered_set<uint32_t> cis;
        for (uint32_t n : order)
            if (op(n) == CHAR_INSTANCE) cis.insert(n);
        return cis.empty() ? order : spineWalk(h, left, targets, &cis);
    }
    // Action a for a copy: a DOMINO aimed at the original's own destructible goes to the copy's, the others go (they would break the
    // original's neighbour); an ANIM of a cloned CHAR_INSTANCE goes to the clone, the other globalAct ones go; the GROUP/TRANSFORM above
    // one that changed are cloned. 0 = nothing left
    uint32_t rewriteAct(uint32_t a, const std::unordered_map<uint32_t, uint32_t> &twins, std::unordered_map<uint32_t, uint32_t> &memo, int depth)
    {
        if (!a || !ok(a, 8) || depth > 16) return a;
        if (const auto it = memo.find(a); it != memo.end()) return it->second;
        memo[a] = a;
        const uint32_t t = u16(a);
        uint32_t out = a;
        if (t == 8)
        {
            if (const auto it = twins.find(u32(a + 0xC) & kMask); it != twins.end())
            {
                out = alloc(0x10, 16);
                copyBytes(out, a, 0x10);
                setPtr(out + 0xC, it->second);
                ++stats["dominoes redirected"];
            }
            else
                out = 0, ++stats["dominoes dropped"];
        }
        else if (t == 2 && twins.count(animTarget(a)))
        {   // ANIM of the copy's own animated part: goes to the clone, by its id2
            out = alloc(0x10, 16);
            copyBytes(out, a, 0x10);
            w16(out + 0xC, uint16_t((u16(a + 0xC) & ~kId2Max) | ((u32(twins.at(animTarget(a))) >> 7) & kId2Max)));
            ++stats["anim actions redirected"];
        }
        else if (globalAct(t))
            out = 0, ++stats["global actions dropped"];
        else if (t == 0)
        {
            std::vector<uint32_t> words, nw, keep;
            for (uint32_t k = 0; k < std::min<uint32_t>(u32(a + 8), 256); ++k) words.push_back(u32(a + 0xC + 4 * k));
            bool changed = false;
            for (uint32_t w : words)
            {
                nw.push_back(rewriteAct(w & kMask, twins, memo, depth + 1));
                changed = changed || nw.back() != (w & kMask);
            }
            if (changed)
            {
                for (size_t k = 0; k < words.size(); ++k)
                    if (nw[k]) keep.push_back(nw[k] == (words[k] & kMask) ? words[k] : nw[k]);
                out = alloc(0xC + 4 * uint32_t(keep.size()), 16);
                copyBytes(out, a, 8);
                w32(out + 8, uint32_t(keep.size()));
                for (size_t k = 0; k < keep.size(); ++k) w32(out + 0xC + 4 * uint32_t(k), keep[k]);
            }
        }
        else if (t == 1)
        {
            const uint32_t w = u32(a + 8);
            uint32_t x = rewriteAct(w & kMask, twins, memo, depth + 1);
            if (x != (w & kMask))
            {
                out = alloc(0x50, 16);   // 16-aligned: vu0CopyMatrix reads the matrix with lq
                copyBytes(out, a, 0x50);
                if (!x) x = alloc(0xC, 16);   // an empty GROUP: doTransform does not test for null
                w32(out + 8, x);
            }
        }
        memo[a] = out;
        return out;
    }
    // Clones `order` (children first) into the arena, twins = original -> clone: child pointers go to the clones, ids registered once
    // go to 0, emitters start off, each CHAR_INSTANCE gets its own animation state and id2, and each DESTRUCTIBLE's actions are
    // rewritten
    void deepClone(const std::vector<uint32_t> &order, std::unordered_map<uint32_t, uint32_t> &twins)
    {
        for (uint32_t n : order)
        {
            const uint32_t size = nodeSize(n), a = alloc(size, 16);
            copyBytes(a, n, size);
            twins[n] = a;
            ++stats["nodes cloned"];
        }
        for (uint32_t n : order)
        {
            const uint32_t a = twins[n], o = op(n), id = ident(n);
            for (uint32_t s : childSlots(n))
                if (const auto it = twins.find(u32(s) & kMask); it != twins.end())
                {
                    setPtr(a + (s - n), it->second);
                    if (parents[it->second].empty()) parents[it->second] = {a};
                }
            if (o == INTERACTIVE)
                ++stats["destructibles copied"];
            else if (o == CHAR_INSTANCE)
                cloneAnimState(n, a);
            else if (o == PART_EMITTER)
            {
                w32(a + 0x5C, u32(n + 0x5C) & ~0x10u);   // isActivated
                ++stats["emitters cloned"];
                if (u32(n + 0x5C) & 8) ++stats["auto-start emitters cloned"];   // isAutoStart: an fx of fx[100] from the load on and a slot of autoEmitters[128]
            }
            // id1 0: the stage's special pieces (3-MILE's chimneys, SANFRAN, columns) and what registers once stay with the original;
            // a pickup id stays (createPickup reads the type), and so does the DESTRUCTIBLE's "never loses health"
            const bool keep = (o == DESTRUCTIBLE && id >= kKeepLo && id < kKeepHi) ||
                              (o != INTERACTIVE && o != DESTRUCTIBLE && (!registersId(n) || (id >= kPickupLo && id < kPickupHi)));
            if (id && !keep) w32(a, u32(n) & 0x3FFFFu), ++stats["ids cleared"];
        }
        std::unordered_map<uint32_t, uint32_t> memo;
        for (uint32_t n : order)
            if (op(n) == DESTRUCTIBLE)
                for (uint32_t k = 0; k < std::min<uint32_t>(u16(n + 0xA), 64); ++k)
                {
                    const uint32_t slot = twins[n] + 0x10 + 12 * k, act = u32(slot) & kMask;
                    if (const uint32_t na = rewriteAct(act, twins, memo, 0); na != act) w32(slot, na);
                }
    }

    // The most an entry can take, checked before writing (a refused entry leaves nothing): cells by the box's diagonal
    int64_t cellsBound(const Path &p) const
    {
        const int n = std::max(0, floorInt((diag(p.box) + 2.0) / cell)) + 2;
        return int64_t(std::min(n, cols)) * std::min(n, rows);
    }
    int64_t actsBound(uint32_t d) const
    {
        int64_t b = 0;
        for (const ActBlock &k : actBlocks(d))
            if (k.type == 0 || k.type == 1 || k.type == 2 || k.type == 8) b += k.size + 15 + (k.type == 1 ? 0xC + 15 : 0);
        return b;
    }
    int64_t privateCost(uint32_t n, bool top) const
    {
        uint32_t head, count;
        switch (op(n))
        {
        case GROUP: head = 0x20, count = u16(n + 8); break;
        case SWITCH: head = 0xC, count = u8(n + 0xB); break;
        case TRANSLATE: head = 0x1C, count = u32(n + 8); break;
        case ROTATE: head = 0x50, count = u32(n + 8); break;
        default: return 0;
        }
        if (const auto it = parents.find(n); !top && (it == parents.end() || it->second.size() != 1)) return 0;
        int64_t c = head + 4 * std::min<uint32_t>(count, 8192) + 15;
        for (uint32_t k : children(n)) c += privateCost(k, false);
        return c;
    }
    int64_t moveCost(uint32_t h, bool turns) const
    {
        int64_t c = op(h) == TRANSLATE && turns ? 0x50 + 4 * int64_t(u32(h + 8)) + 15 : 0;
        for (uint32_t pa : pathsThrough(h)) c += 8 * cellsBound(path(pa));
        return c;
    }
    int64_t copyCost(uint32_t h, size_t n, const std::vector<uint32_t> &order, bool pickup) const
    {
        int64_t per = 0, cis = 0;
        if (pickup)
            per = privateCost(h, true);
        else
            for (uint32_t x : order)
            {
                per += nodeSize(x) + 15 + (op(x) == DESTRUCTIBLE ? actsBound(x) : 0) + (op(x) == CHAR_INSTANCE ? animStateCost(x) : 0);
                cis += op(x) == CHAR_INSTANCE;
            }
        if (op(h) == TRANSLATE) per += 0x50 + 4 * int64_t(u32(h + 8)) + 15;   // toRotate, when the copy turns
        for (uint32_t pa : pathsThrough(h))
        {
            const Path p = path(pa);
            per += 0x24 + 4 * p.len + 3 + 8 * cellsBound(p);
        }
        const int64_t mgrCost = cis ? 8 + 4 * (int64_t(instances().size()) + cis * int64_t(n)) + 15 : 0;   // registerInstances
        return 0x20 + 4 * int64_t(1 + n) + 15 + per * int64_t(n) + mgrCost;
    }

    // Copies of handle h's object, each in its place; a GROUP in the original's place in the parent holds the original and the copies.
    // Pickup: handle, id GROUP, SWITCH and the GROUPs between them of their own (clonePrivate); the rest, deep copy: its own handle and
    // every node that keeps per-object state with the nodes between them (spine), meshes, collision, GS contexts and actions shared. Each
    // copy gets its own collision paths; the cloned CHAR_INSTANCEs go into a new ANIM_MGR. `extra` is what the same entry's move takes
    // afterwards.
    void copy(uint32_t h, const std::vector<Place> &places, int64_t extra)
    {
        uint32_t ist = 0;
        bool pickup = false;
        for (uint32_t c : children(h))
        {
            if (op(c) == INTERACTIVE && !ist) ist = c;
            if (op(c) == GROUP && ident(c) >= kPickupLo && ident(c) < kPickupHi) pickup = true;
        }
        int left = 0;
        std::vector<uint32_t> order;
        if (pickup) {}
        else if (shallow)
        {
            for (uint32_t x : subtree(h))
                if (x != ist && op(x) == INTERACTIVE) throw PatchError(fmt("copy of %07x: it has destructibles inside it (a shallow copy cannot)", h));
            if (ist) order = {u32(ist + 0xC) & kMask, ist};
            order.push_back(h);
        }
        else
            order = spine(h, left);
        if (!mgr && std::any_of(order.begin(), order.end(), [&](uint32_t x) { return op(x) == CHAR_INSTANCE; }))
            throw PatchError(fmt("copy of %07x: it has an animated part and the stage has no ANIM_MGR", h));
        const int64_t cost = copyCost(h, places.size(), order, pickup) + extra;
        if (cost > int64_t(arenaFree()))
            throw PatchError(fmt("copy of %07x: %zu copies take up to %lld bytes, the arena has %u left", h, places.size(), (long long)cost, arenaFree()));
        std::unordered_map<uint32_t, Weight> wm;
        weigh(h, wm);
        const int64_t need = int64_t(places.size()) * (wm[h].load + wm[h].deb);
        if (interUsed + need > kInteractives)
            throw PatchError(fmt("copy of %07x: %zu copies take %lld interactives, %lld of %lld are taken", h, places.size(), (long long)need,
                                 (long long)interUsed, (long long)kInteractives));
        interUsed += need;
        const uint32_t p = parentOf(h);
        const M4 before = world(h, false);
        const V3 oldPos = pos3(world(h));
        const std::vector<uint32_t> paths = pathsThrough(h);
        const uint32_t wrap = alloc(0x20 + 4 * uint32_t(1 + places.size()), 16);
        const uint32_t po = op(p);
        w32(wrap, GROUP);
        w32(wrap + 4, po == GROUP || po == TRANSLATE || po == ROTATE || po == SCALE ? u32(p + 4) : 0);
        w16(wrap + 8, 1);     // numKids grows as each copy is ready
        w16(wrap + 0xA, 7);   // visual | collision | noFOV
        w32(wrap + 0x20, h);
        for (uint32_t s : childSlots(p))
            if ((u32(s) & kMask) == h) setPtr(s, wrap);
        parents[wrap] = {p};
        parents[h] = {wrap};
        wraps.push_back(wrap);
        for (size_t i = 0; i < places.size(); ++i)
        {
            std::unordered_map<uint32_t, uint32_t> twins;
            uint32_t hc;
            if (pickup)   // LevelPickups/Pickup::init write to the id GROUP (id2, numKids) and the SWITCH (whichChild)
                hc = clonePrivate(h, true);
            else
                deepClone(order, twins), hc = twins[h];
            parents[hc] = {wrap};
            hc = place(hc, places[i].pos, places[i].heading);
            setExtras(hc, places[i].ex);
            w32(wrap + 0x24 + 4 * uint32_t(i), hc);   // after place: the new ROTATE takes the TRANSLATE's place
            twins[h] = hc;
            const M4 carry = carryFrom(before, hc);
            for (uint32_t pa : paths)
            {
                const Path q = path(pa);
                const uint32_t np = alloc(0x24 + 4 * uint32_t(q.len));
                copyBytes(np, pa, 0x24);
                w32(np + 0x1C, uint32_t(q.len));   // the clamped length: the game walks no further than the nodes written
                w32(np + 0x18, 0);
                for (size_t k = 0; k < q.nodes.size(); ++k)
                {
                    const auto it = twins.find(q.nodes[k]);
                    w32(np + 0x24 + 4 * uint32_t(k), (u32(pa + 0x24 + 4 * uint32_t(k)) & ~kMask) | (it == twins.end() ? q.nodes[k] : it->second));
                }
                redo(np, carry);
                ++stats["paths added"];
            }
            growSpheres(hc, oldPos);
            if (!std::isnan(places[i].scale)) setScale(hc, places[i].scale);
            w16(wrap + 8, uint16_t(2 + i));
            ++stats["copies"];
        }
        registerInstances();
        if (left) stats["emitters left shared"] += left * int(places.size());
    }

    static constexpr double kCoordMax = 1e9;   // the largest coordinate a patch may give (stock stages span a few thousand units)
    static bool num3(const json::Value *v, V3 &out)
    {
        if (!v || v->type != json::Value::Arr || v->arr.size() != 3) return false;
        for (int i = 0; i < 3; ++i)
        {
            if (!v->arr[i].isInt()) return false;
            out.v[i] = v->arr[i].asNum();
            // finite and far inside float range: a coordinate past it would become inf in guest RAM and NaN in the boxes and spheres
            if (!std::isfinite(out.v[i]) || std::fabs(out.v[i]) > kCoordMax) return false;
        }
        return true;
    }
    static double headingOf(const json::Value &e)
    {
        const json::Value *h = e.get("heading");
        return h && h->isInt() && std::isfinite(h->asNum()) ? h->asNum() : std::nan("");
    }
    // "grid": {"min": [x, y], "max": [x, y]}: a bigger collision grid, in the arena (lvl.py LevelPatch.apply_grid, same arithmetic and
    // order): cells of the same size, columns = floor(width / cell) + 1, each path listed again in its box's cells, the image's root
    // pointing to the new grid, the old list's nodes reused. Checks everything before writing
    void applyGrid(const json::Value &g)
    {
        const auto xy = [](const json::Value *v, double (&o)[2]) {
            if (!v || v->type != json::Value::Arr || v->arr.size() != 2 || !v->arr[0].isInt() || !v->arr[1].isInt()) return false;
            o[0] = v->arr[0].asNum(), o[1] = v->arr[1].asNum();
            return std::isfinite(o[0]) && std::isfinite(o[1]);
        };
        double lo[2], hi2[2];
        if (g.type != json::Value::Obj || !xy(g.get("min"), lo) || !xy(g.get("max"), hi2)) throw PatchError("\"grid\" needs \"min\" and \"max\" as [x, y]");
        if (lo[0] > minX || lo[1] > minY || hi2[0] < maxX || hi2[1] < maxY)
            throw PatchError(fmt("\"grid\" (%.0f %.0f)-(%.0f %.0f) does not hold the stage's (%.0f %.0f)-(%.0f %.0f)", lo[0], lo[1], hi2[0], hi2[1], minX, minY, maxX, maxY));
        const double wc = std::floor((hi2[0] - lo[0]) / cell) + 1, wr = std::floor((hi2[1] - lo[1]) / cell) + 1;
        if (wc * wr > 65536.0) throw PatchError(fmt("\"grid\" of %.0f x %.0f cells: at most 65536 cells", wc, wr));
        const int nc = int(wc), nr = int(wr);
        // the cells and the moving-object lists (csListArr: one pointer per cell), and the list nodes the paths take past the old
        // lists' nodes, so a grid that would fill the arena halfway is refused before anything is written
        const double fx = float(lo[0]), fy = float(lo[1]);   // the corner as the new grid stores it, which cellsFor then reads
        int64_t listed = 0;
        for (const auto &kv : cells)
        {
            const Box b = path(kv.first).box;
            const auto span = [&](double mn, double mx, double o, int k) {
                return std::max<int64_t>(0, std::min(k - 1, floorInt((mx - o) / cell)) - std::max(0, floorInt((mn - o) / cell)) + 1);
            };
            listed += span(b.mn.v[0], b.mx.v[0], fx, nc) * span(b.mn.v[1], b.mx.v[1], fy, nr);
        }
        int64_t oldNodes = int64_t(freeNodes.size());
        for (int i = 0; i < cols * rows; ++i)
        {
            uint32_t ln = u32(grid + 0x20 + 4 * i) & kMask;
            for (int guard = 0; ln && ok(ln, 8) && guard < 100000; ++guard) ++oldNodes, ln = u32(ln) & kMask;
        }
        const int64_t need = 0x20 + 8 * int64_t(nc) * nr + 31 + 8 * std::max<int64_t>(0, listed - oldNodes);
        if (need > int64_t(arenaFree()))
            throw PatchError(fmt("\"grid\" of %d x %d cells needs %lld bytes, the arena has %u", nc, nr, (long long)need, arenaFree()));
        const uint32_t old = grid;
        const int oc = cols, orow = rows;
        std::vector<uint32_t> nodes;   // the old lists' nodes, cell by cell, head first
        for (int i = 0; i < cols * rows; ++i)
        {
            uint32_t ln = u32(old + 0x20 + 4 * i) & kMask;
            for (int guard = 0; ln && ok(ln, 8) && guard < 100000; ++guard) nodes.push_back(ln), ln = u32(ln) & kMask;
        }
        const uint32_t nu = alloc(0x20 + 4 * uint32_t(nc * nr), 16);
        const uint32_t csLists = alloc(4 * uint32_t(nc * nr), 4);   // empty: the game indexes it by cell, the disc's has one entry per old cell
        copyBytes(nu, old, 0x20);
        setPtr(nu + 0x1C, csLists);
        w16(nu + 4, uint16_t(nc)), w16(nu + 6, uint16_t(nr));
        wf32(nu + 8, cell), wf32(nu + 0xC, lo[0]), wf32(nu + 0x10, lo[1]), wf32(nu + 0x14, hi2[0]), wf32(nu + 0x18, hi2[1]);
        const uint32_t nroots = u32(kBase);
        for (uint32_t i = 0; i < nroots && i < 4096; ++i)
            if ((u32(kBase + 4 + 4 * i) & kMask) == old) setPtr(kBase + 4 + 4 * i, nu);
        for (uint32_t &r : roots)
            if (r == old) r = nu;
        grid = nu, cols = nc, rows = nr;
        cell = f32(grid + 8), minX = f32(grid + 0xC), minY = f32(grid + 0x10), maxX = f32(grid + 0x14), maxY = f32(grid + 0x18);
        freeNodes.insert(freeNodes.begin(), nodes.rbegin(), nodes.rend());
        const int before = stat("new list nodes");
        for (auto &kv : cells)
        {
            const std::set<int> cs = cellsFor(path(kv.first).box);
            for (int c : cs) link(c, kv.first);
            kv.second = cs;
        }
        stats["grid cells"] = nc * nr;
        log.push_back(fmt("grid: %d x %d cells (was %d x %d), x [%.0f, %.0f] y [%.0f, %.0f]; %zu paths listed again, %d new list nodes", nc, nr, oc, orow,
                          lo[0], maxX, lo[1], maxY, cells.size(), stat("new list nodes") - before));
    }
    // "walls": "off": the invisible boundary walls stop colliding (lvl.py LevelPatch.apply_walls, same rule and order): the grid's POLY_COLL
    // paths flat in x or y (a box under 10 thick), at least 600 tall and 1500 long; the leaf is left with no objects (numObjs 0,
    // hdTestNode walks none)
    void applyWalls(const json::Value &spec)
    {
        if (spec.type != json::Value::Str || spec.s != "off") throw PatchError("\"walls\" is \"off\"");
        std::string names;
        int n = 0;
        for (const auto &kv : cells)
        {
            const Path p = path(kv.first);
            if (p.nodes.empty() || op(p.nodes.back()) != POLY_COLL) continue;
            const double sx = p.box.mx.v[0] - p.box.mn.v[0], sy = p.box.mx.v[1] - p.box.mn.v[1], sz = p.box.mx.v[2] - p.box.mn.v[2];
            if (std::min(sx, sy) >= 10.0 || sz < 600.0 || std::max(sx, sy) < 1500.0) continue;
            w32(p.nodes.back() + 4, 0);
            names += fmt("%s%s=%.0f", n ? ", " : "", sx < sy ? "x" : "y", sx < sy ? p.box.mn.v[0] : p.box.mn.v[1]);
            ++n;
        }
        if (!n) throw PatchError("the stage has no boundary walls");
        stats["boundary walls off"] += n;
        log.push_back(fmt("walls: %d boundary walls off (%s)", n, names.c_str()));
    }
    // "clear": "scenery" (lvl.py LevelPatch.apply_clear, same rule): the stage's bare scenery stops being drawn and colliding. Bare = no
    // TRANSLATE, ROTATE, SCALE, SWITCH, DESTRUCTIBLE, INTERACTIVE, CHAR_INSTANCE, ANIM_XFORM, SKEL_BONE or ANIM_SCALE above (what has a
    // handle and what is animated stays with "objects") and, in the drawing, outside the sky (GROUP of id 2); a node with an id stays (the game
    // finds it by its id). Each OBJECT and PART_EMITTER leaves its parent (the slot points to a NULL node; the node itself is not written: a copy
    // that shares it keeps it); each POLY_COLL/COLL_VOL path leaves every cell. Cameras (COLL_TRIG) stay. Runs before "objects".
    static bool coverOp(uint32_t o)
    {
        return o == TRANSLATE || o == ROTATE || o == SCALE || o == SWITCH || o == DESTRUCTIBLE || o == INTERACTIVE || o == CHAR_INSTANCE ||
               o == ANIM_XFORM || o == SKEL_BONE || o == ANIM_SCALE;
    }
    void applyClear(const json::Value &spec)
    {
        if (spec.type != json::Value::Str || spec.s != "scenery") throw PatchError("\"clear\" is \"scenery\"");
        std::vector<uint32_t> slots;
        std::set<uint32_t> seenSlots;
        std::set<std::pair<uint32_t, bool>> seen;
        std::function<void(uint32_t, bool)> walk = [&](uint32_t n, bool sky)
        {
            if (!seen.insert({n, sky}).second) return;
            for (uint32_t s : childSlots(n))
            {
                if (!ok(s)) continue;
                const uint32_t c = u32(s) & kMask;
                if (!c || !ok(c)) continue;
                const uint32_t o = op(c);
                if (coverOp(o)) continue;
                if ((o == OBJECT || o == PART_EMITTER) && !sky && !(u32(c) >> 6) && seenSlots.insert(s).second) slots.push_back(s);
                else if (o != OBJECT && o != PART_EMITTER) walk(c, sky || (o == GROUP && ident(c) == 2));
            }
        };
        for (uint32_t r : roots)
            if (op(r) != ANIM_MGR && !coverOp(op(r))) walk(r, op(r) == GROUP && ident(r) == 2);
        std::vector<uint32_t> paths;
        for (const auto &kv : cells)
        {
            const Path p = path(kv.first);
            if (p.nodes.empty() || (op(p.nodes.back()) != POLY_COLL && op(p.nodes.back()) != COLL_VOL)) continue;
            bool covered = false;
            for (uint32_t n : p.nodes) covered = covered || coverOp(op(n));
            if (!covered) paths.push_back(kv.first);
        }
        if (slots.empty() && paths.empty()) throw PatchError("the stage has no bare scenery");
        if (!slots.empty())
        {
            const uint32_t nul = alloc(0x10, 16);
            w32(nul, NUL);
            for (uint32_t s : slots) setPtr(s, nul);
        }
        for (uint32_t pa : paths) setCells(pa, {});
        stats["scenery cleared"] += int(slots.size());
        stats["scenery paths removed"] += int(paths.size());
        log.push_back(fmt("clear: %zu OBJECTs and emitters of the bare scenery out, %zu collision paths out", slots.size(), paths.size()));
    }
    void apply(const json::Value &patch)
    {
        if (const json::Value *gs = patch.get("grid"))
        {
            try
            {
                applyGrid(*gs);
            }
            catch (const PatchError &e)
            {   // nothing was written: the objects keep the disc's grid
                log.push_back(fmt("grid skipped: %s", e.what()));
            }
        }
        if (const json::Value *ws = patch.get("walls"))
        {
            try
            {
                applyWalls(*ws);
            }
            catch (const PatchError &e)
            {
                log.push_back(fmt("walls skipped: %s", e.what()));
            }
        }
        if (const json::Value *cs = patch.get("clear"))
        {
            try
            {
                applyClear(*cs);
            }
            catch (const PatchError &e)
            {
                log.push_back(fmt("clear skipped: %s", e.what()));
            }
        }
        const json::Value *objs = patch.get("objects");
        if (!objs) return;   // only "props" or "peds" (lvl.py reads the missing list as empty)
        if (objs->type != json::Value::Arr) throw PatchError("\"objects\" is not a list");
        for (size_t k = 0; k < objs->arr.size(); ++k)
        {
            const json::Value &e = objs->arr[k];
            try
            {
                const json::Value *hv = e.get("handle");
                uint32_t h = 0;
                if (hv && hv->type == json::Value::Str)   // strtoull: unsigned long is 32 bits on Windows and wasm, 64 on the Mac
                {
                    const unsigned long long v = std::strtoull(hv->s.c_str(), nullptr, 0);
                    h = v > 0xFFFFFFFFull ? 0 : uint32_t(v);
                }
                else if (hv && hv->isInt()) h = uint32_t(hv->asInt());
                const json::Value *delV = e.get("delete");
                if (delV && delV->asBool() && inTree.count(h))
                {
                    // an object inside another that an earlier entry deleted (a rooftop sign, in a state of the building): the node above is
                    // NUL now, so it goes with it and its position no longer matches "from"
                    const std::vector<uint32_t> up = chain(h);
                    uint32_t gone = 0;
                    for (size_t i = 0; i + 1 < up.size() && !gone; ++i)
                        if (op(up[i]) == NUL) gone = up[i];
                    if (gone)
                    {
                        log.push_back(fmt("entry %zu: handle %07x is inside %07x, which an earlier entry deleted: it goes with it", k, h, gone));
                        continue;
                    }
                }
                // (an object with no TRANSLATE/ROTATE of its own and its INTERACTIVE node: it does not move, but it can be deleted)
                if (!inTree.count(h) || !(op(h) == TRANSLATE || op(h) == ROTATE || (op(h) == INTERACTIVE && delV && delV->asBool())))
                    throw PatchError(fmt("handle %07x is not a TRANSLATE/ROTATE of the stage", h));
                if (parents[h].size() != 1) throw PatchError(fmt("handle %07x has %zu parents", h, parents[h].size()));
                const V3 pos = pos3(world(h));
                V3 from;
                if (!num3(e.get("from"), from)) throw PatchError("no \"from\" [x, y, z]");
                for (int i = 0; i < 3; ++i)
                    if (std::fabs(pos.v[i] - from.v[i]) > kFromTol)
                        throw PatchError(fmt("handle %07x is at (%.1f %.1f %.1f), not at \"from\" (%.1f %.1f %.1f): another .NGP?", h, pos.v[0],
                                             pos.v[1], pos.v[2], from.v[0], from.v[1], from.v[2]));
                if (children(h).size() > 1) log.push_back(fmt("entry %zu: handle %07x holds %zu objects; they all go", k, h, children(h).size()));
                const json::Value *del = e.get("delete");
                const bool deleting = del && del->asBool();
                const bool moving = !deleting && (e.get("pos") || e.get("heading"));
                V3 to = pos;   // checked here, before the copies and the extras write anything
                if (moving && e.get("pos") && !num3(e.get("pos"), to)) throw PatchError("\"pos\" is not [x, y, z]");
                int64_t extra = moving ? moveCost(h, !std::isnan(headingOf(e))) : 0;
                const Extras mine = deleting ? Extras{} : extrasOf(e, h, "entry");   // "hp" and "traffic": checked before anything is written
                leafCache.clear();
                const double sc = deleting ? std::nan("") : scaleOf(e, h, "entry");   // "scale": the same
                const auto scaled = [](double k) { return !std::isnan(k) && std::fabs(k - 1.0) > 1e-6; };
                if (scaled(sc)) extra += scaleCost(h, sc);
                if (const json::Value *cp = e.get("copies"); cp && cp->type == json::Value::Arr && !cp->arr.empty())
                {
                    std::vector<Place> places;
                    for (const json::Value &c : cp->arr)
                    {
                        Place pl;
                        if (!num3(c.get("pos"), pl.pos)) throw PatchError("a copy without \"pos\" [x, y, z]");
                        pl.heading = headingOf(c);
                        const Extras own = extrasOf(c, h, "a copy");   // a copy takes what its entry says, unless it says its own
                        pl.ex = {own.hp >= 0 ? own.hp : mine.hp, own.traffic >= 0 ? own.traffic : mine.traffic};
                        const double ownScale = scaleOf(c, h, "a copy");
                        pl.scale = std::isnan(ownScale) ? sc : ownScale;
                        if (scaled(pl.scale)) extra += scaleCost(h, pl.scale);
                        places.push_back(pl);
                    }
                    copy(h, places, extra);
                }
                else if (extra > int64_t(arenaFree()))
                    throw PatchError(fmt("handle %07x: the move takes up to %lld bytes, the arena has %u left", h, (long long)extra, arenaFree()));
                if (deleting)
                    erase(h);
                else
                {
                    setExtras(h, mine);
                    if (moving)
                    {
                        h = move(h, to, headingOf(e));
                    }
                    if (!std::isnan(sc)) setScale(h, sc);
                }
            }
            catch (const PatchError &err)
            {
                log.push_back(fmt("entry %zu skipped: %s", k, err.what()));
                ++stats["skipped"];
            }
        }
        if (stats.count("deleted")) cutIncoming();
        if (!objs->arr.empty())
        {
            const std::array<int64_t, 3> b = interactives();
            log.push_back(fmt("interactives: %lld of %lld before the patch, %lld after (%lld taken at load, %lld debris pickups at most, "
                              "%lld spare)", (long long)(interBefore[0] + interBefore[1] + interBefore[2]), (long long)kInteractives,
                              (long long)(b[0] + b[1] + b[2]), (long long)b[0], (long long)b[1], (long long)b[2]));
        }
    }

    // The disc's rules over the whole grid (lvl.py check_collision): each box by the rule, each path in its box's cells
    std::string check() const
    {
        int boxOk = 0, boxBad = 0, cellOk = 0, skipped = 0;
        double worst = 0.0;
        for (const auto &[a, cs] : cells)
        {
            const Path p = path(a);
            if (cellsFor(p.box) == cs) ++cellOk;
            Box bb;
            if (!pathBox(p, bb)) { ++skipped; continue; }
            double e = 0.0;
            for (int i = 0; i < 3; ++i) e = std::max({e, std::fabs(bb.mn.v[i] - p.box.mn.v[i]), std::fabs(bb.mx.v[i] - p.box.mx.v[i])});
            worst = std::max(worst, e);
            (e < 1.01 ? boxOk : boxBad)++;
        }
        return fmt("box rule: %d ok, %d off, %d not redone (worst %.2f); cell rule: %d of %zu paths", boxOk, boxBad,
                   skipped, worst, cellOk, cells.size());
    }
};

// ------------------------------------------------------------------ traffic and pedestrian nets (lvl.py cut_nets)
// Vehicles and pedestrians walk PathNet::fodder and ::ped without looking at the collision. They are ready at dbInitDb entry
// (InitBeforeDbLoad comes before LoadLevelFiles) and nobody holds a pointer into them yet (vehicles and PedGroups are born in dbInitDb's walk).
// A vehicle link whose lane (width*10 to each side) crosses a new box goes both ways, as in PathNode::removePath; a pedestrian
// segment (two nodes linked only to each other) keeps its free stretches (the extras become new pairs) or goes, and nodes with no link
// leave the list (PedGroup reads paths[0] of the nearest node without looking at the count). Nodes: u16 numNodes at +0, 0x30 each from +0x10.
// Pedestrians: only a wall cuts (a box rising kPedWall above the segment; curbs and low bases are walked over), at kPedMargin from it
// (the disc's segments already run along the walls); each free piece of kPedMinLen or more stays, the first in the segment's nodes.
constexpr double kPedMinLen = 30.0, kPedMargin = 15.0, kPedWall = 40.0;
constexpr size_t kNetNodes = 255;
struct NetLink { uint16_t node; uint8_t width, drop; };
struct NetNode { std::array<uint8_t, 0x30> raw; V3 pos; uint8_t type; std::vector<NetLink> links; };

constexpr uint32_t kNetBytes = 0x10 + 0x30 * 256;   // the most readNet reads and writeNet writes
bool netFits(uint32_t net) { return net && (net & kRamMask) <= kRamMask + 1 - kNetBytes; }

std::vector<NetNode> readNet(const uint8_t *rdram, uint32_t net)
{
    net &= kRamMask;
    uint16_t n;
    std::memcpy(&n, rdram + net, 2);
    std::vector<NetNode> out(std::min<uint16_t>(n, 256));
    for (size_t i = 0; i < out.size(); ++i)
    {
        NetNode &d = out[i];
        std::memcpy(d.raw.data(), rdram + net + 0x10 + 0x30 * i, 0x30);
        float f[3];
        std::memcpy(f, d.raw.data(), 12);
        d.pos = {{f[0], f[1], f[2]}};
        d.type = d.raw[0x10];
        for (int j = 0; j < std::min<int>(d.raw[0x11], 6); ++j)
        {
            NetLink l;
            std::memcpy(&l.node, &d.raw[0x12 + 4 * j], 2);
            l.width = d.raw[0x14 + 4 * j], l.drop = d.raw[0x15 + 4 * j];
            d.links.push_back(l);
        }
    }
    return out;
}
void writeNet(uint8_t *rdram, uint32_t net, const std::vector<NetNode> &nodes)
{
    net &= kRamMask;
    guestmem::put<uint16_t>(rdram, net, uint16_t(nodes.size()));
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        std::array<uint8_t, 0x30> r = nodes[i].raw;
        const float f[3] = {float(nodes[i].pos.v[0]), float(nodes[i].pos.v[1]), float(nodes[i].pos.v[2])};
        std::memcpy(r.data(), f, 12);
        r[0x11] = uint8_t(nodes[i].links.size());
        for (size_t j = 0; j < nodes[i].links.size(); ++j)
        {
            std::memcpy(&r[0x12 + 4 * j], &nodes[i].links[j].node, 2);
            r[0x14 + 4 * j] = nodes[i].links[j].width, r[0x15 + 4 * j] = nodes[i].links[j].drop;
        }
        guestmem::copy(rdram, net + 0x10 + 0x30 * uint32_t(i), r.data(), 0x30);
    }
}

std::vector<std::string> cutNets(uint8_t *rdram, const Nets &nets, const std::vector<Footprint> &fps)
{
    std::vector<std::string> log;
    if (fps.empty()) return log;
    auto covered = [&](const V3 &a, const V3 &b, double margin, double wall = -1.0) {
        std::vector<std::pair<double, double>> out;
        for (const Footprint &fp : fps)
        {
            if (std::max(a.v[2], b.v[2]) < fp.zmin - 50.0 || std::min(a.v[2], b.v[2]) > fp.zmax) continue;
            if (wall >= 0.0 && fp.zmax - std::max(a.v[2], b.v[2]) < wall) continue;
            double t0, t1;
            if (segInPoly(a, b, fp.poly, margin, t0, t1)) out.push_back({t0, t1});
        }
        return out;
    };
    auto linked = [](const NetNode &n, size_t k) {
        return std::any_of(n.links.begin(), n.links.end(), [&](const NetLink &l) { return l.node == k; });
    };
    auto unlinkNodes = [](std::vector<NetNode> &nodes, size_t i, size_t k) {
        auto drop = [](NetNode &n, size_t other) {
            n.links.erase(std::remove_if(n.links.begin(), n.links.end(), [&](const NetLink &l) { return l.node == other; }), n.links.end());
        };
        drop(nodes[i], k), drop(nodes[k], i);
    };

    std::vector<NetNode> car = netFits(nets.fodder) ? readNet(rdram, nets.fodder) : std::vector<NetNode>{};
    std::vector<std::pair<size_t, size_t>> cut;
    for (size_t i = 0; i < car.size(); ++i)
    {
        if (car[i].type != 0 && car[i].type != 3) continue;   // 1 and 2 fly
        for (const NetLink &l : car[i].links)
            if (l.node < car.size() && (l.node > i || !linked(car[l.node], i)) && !covered(car[i].pos, car[l.node].pos, l.width * 10.0).empty())
                cut.push_back({i, l.node});
    }
    for (const auto &[i, k] : cut)
    {
        unlinkNodes(car, i, k);
        log.push_back(fmt("vehicles: link %zu-%zu cut", i, k));
    }
    if (!cut.empty()) writeNet(rdram, nets.fodder, car);

    std::vector<NetNode> ped = netFits(nets.ped) ? readNet(rdram, nets.ped) : std::vector<NetNode>{};
    bool pedChanged = false;
    const size_t pedCount = ped.size();   // the new pairs are born outside every footprint
    for (size_t i = 0; i < pedCount; ++i)
    {
        const std::vector<NetLink> links = ped[i].links;
        for (const NetLink &l : links)
        {
            const size_t k = l.node;
            if (k >= ped.size() || (k < i && linked(ped[k], i))) continue;
            const V3 a = ped[i].pos, b = ped[k].pos;
            auto ivs = covered(a, b, kPedMargin, kPedWall);
            if (ivs.empty()) continue;
            const bool pair = ped[i].links.size() == 1 && ped[k].links.size() == 1 && ped[k].links[0].node == i;
            const double seg = std::sqrt((b.v[0] - a.v[0]) * (b.v[0] - a.v[0]) + (b.v[1] - a.v[1]) * (b.v[1] - a.v[1]) +
                                         (b.v[2] - a.v[2]) * (b.v[2] - a.v[2]));
            std::sort(ivs.begin(), ivs.end());
            std::vector<std::pair<double, double>> gaps;
            double t = 0.0;
            auto gap = [&](double s, double e) { if (pair && (e - s) * seg >= kPedMinLen) gaps.push_back({s, e}); };
            for (const auto &[t0, t1] : ivs)
            {
                if (t0 > t) gap(t, t0);
                t = std::max(t, t1);
            }
            if (t < 1.0) gap(t, 1.0);
            pedChanged = true;
            if (gaps.empty())
            {
                unlinkNodes(ped, i, k);
                log.push_back(fmt("pedestrians: segment %zu-%zu removed", i, k));
                continue;
            }
            auto at = [&](double s) { V3 r; for (int j = 0; j < 3; ++j) r.v[j] = a.v[j] + s * (b.v[j] - a.v[j]); return r; };
            ped[i].pos = at(gaps[0].first), ped[k].pos = at(gaps[0].second);
            std::string pieces = fmt("%.0f", (gaps[0].second - gaps[0].first) * seg);
            for (size_t g = 1; g < gaps.size() && ped.size() + 2 <= kNetNodes; ++g)
            {
                const uint16_t m = uint16_t(ped.size());
                NetNode na = ped[i], nb = ped[k];
                na.pos = at(gaps[g].first), nb.pos = at(gaps[g].second);
                na.links = {{uint16_t(m + 1), l.width, l.drop}}, nb.links = {{m, l.width, l.drop}};
                ped.push_back(na), ped.push_back(nb);
                pieces += fmt(" + %.0f (new %u-%u)", (gaps[g].second - gaps[g].first) * seg, unsigned(m), unsigned(m + 1));
            }
            log.push_back(fmt("pedestrians: segment %zu-%zu (%.0f) clipped to %s", i, k, seg, pieces.c_str()));
        }
    }
    std::vector<size_t> keep;
    for (size_t i = 0; i < ped.size(); ++i)
        if (!ped[i].links.empty()) keep.push_back(i);
    if (keep.size() < ped.size())
    {
        log.push_back(fmt("pedestrians: %zu nodes removed, %zu left", ped.size() - keep.size(), keep.size()));
        std::unordered_map<size_t, uint16_t> remap;
        for (size_t j = 0; j < keep.size(); ++j) remap[keep[j]] = uint16_t(j);
        std::vector<NetNode> out;
        for (size_t i : keep)
        {
            NetNode n = ped[i];
            std::vector<NetLink> ls;
            for (NetLink l : n.links)
                if (auto it = remap.find(l.node); it != remap.end()) l.node = it->second, ls.push_back(l);
            n.links = ls;
            out.push_back(n);
        }
        ped = out;
    }
    if (pedChanged) writeNet(rdram, nets.ped, ped);
    return log;
}
} // namespace

Result apply(uint8_t *ram, const json::Value &patch, const Options &opt)
{
    Result r;
    Stage st{ram};
    if (!st.load())
        return r;
    r.loaded = true;
    r.before = st.check();
    st.shallow = opt.shallow;
    st.interBefore = st.interactives();
    st.interUsed = st.interBefore[0] + st.interBefore[1] + st.interBefore[2];
    try
    {
        st.apply(patch);
    }
    catch (const PatchError &e)
    {   // only a full arena gets here: what was written stays
        st.log.push_back(fmt("stopped halfway: %s", e.what()));
    }
    for (std::string &l : cutNets(ram, opt.nets, st.footprints))
        st.log.push_back(std::move(l));
    r.after = st.check();
    r.stats = st.stats;
    r.log = std::move(st.log);
    r.pathLines = std::move(st.pathLines);
    r.wraps = st.wraps;
    r.hpNodes = st.hpNodes;
    r.arenaTop = st.arenaTop;
    // the rest of the top's 4 KB page: the rollback snapshot and the state hash take the arena by whole pages
    if (const uint32_t page = (r.arenaTop + 0xFFFu) & ~0xFFFu; r.arenaTop > kArena && page > r.arenaTop)
        guestmem::fill(ram, r.arenaTop, 0, page - r.arenaTop);
    return r;
}

bool stageInfo(const json::Value &patch, StageInfo &out, std::vector<std::string> &why)
{
    out = StageInfo{};
    const json::Value *big = patch.get("bigMap"), *view = patch.get("view");
    if (!big && !view)
        return false;
    if (big)
    {
        if (big->type == json::Value::Bool)
            out.bigMap = big->b;
        else
            why.push_back("\"bigMap\" is true or false");
    }
    if (!view)
        return true;
    if (view->type != json::Value::Obj)
    {
        why.push_back("\"view\" is an object: {\"farClip\": n, \"fog\": [min, max], \"fogMaxVal\": n}");
        return true;
    }
    const auto number = [](const json::Value *v, double &d) { return v && v->isNum() && std::isfinite(d = v->asNum()); };
    double d = 0;
    if (const json::Value *v = view->get("farClip"))
    {
        // checked as the float the gate gets (1e-50 is over 0 as a double, 0 as a float)
        if (const float f = number(v, d) && d > -1e9 && d < 1e9 ? float(d) : 0.f; f > 0.f)
            out.farClip = f;
        else
            why.push_back("\"farClip\" is a distance over 0");
    }
    if (const json::Value *v = view->get("fog"))
    {
        double lo = 0, hi = 0;
        const bool pair = v->type == json::Value::Arr && v->arr.size() == 2 && number(&v->arr[0], lo) && number(&v->arr[1], hi) &&
                          lo > -1e9 && lo < 1e9 && hi > -1e9 && hi < 1e9;
        const float flo = pair ? float(lo) + 0.f : 0.f, fhi = pair ? float(hi) : 0.f;   // + 0: -0 becomes 0
        if (pair && flo >= 0.f && flo < fhi)
            out.fogMin = flo, out.fogMax = fhi;
        else
            why.push_back("\"fog\" is [min, max], distances with min under max");
    }
    if (const json::Value *v = view->get("fogMaxVal"))
    {
        if (number(v, d) && d >= 1 && d <= 255 && d == std::floor(d))   // 0 is "the stage's own"
            out.fogMaxVal = float(d);
        else
            why.push_back("\"fogMaxVal\" is a whole number from 1 to 255");
    }
    return true;
}
}
