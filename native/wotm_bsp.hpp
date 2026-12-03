// ABOUTME: The game's building collision queries (BSP volumes of CONTROL nodes) read from RAM: point leaf, segment hit, and whether a
// ABOUTME: segment is blocked by the buildings a collection met. Pure and read-only; used by Scene (wotm_native.hpp), tested in native/tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "wotm_interp.hpp"

namespace wotm::bsp
{
// A world point in the node's own space (the inverse of the node's matrix; row vectors, scale included)
inline void toLocal(const M4 &m, const float w[3], float out[3])
{
    for (int c = 0; c < 3; ++c)
    {
        const float *r = m.m[c];
        const float n2 = r[0] * r[0] + r[1] * r[1] + r[2] * r[2];
        out[c] = n2 > 1e-9f ? ((w[0] - m.m[3][0]) * r[0] + (w[1] - m.m[3][1]) * r[1] + (w[2] - m.m[3][2]) * r[2]) / n2 : 0.f;
    }
}

// Leaf where the point lands (0x200 = air), same as bspPointTest. `R` is a read-only view of guest RAM (wotm::Ram).
template <class R>
int pointLeaf(const R &ram, uint32_t b, const float p[3])
{
    int ret = 0x200;
    for (int guard = 0; b && ram.ok(b, 32) && guard < 64; ++guard)
    {
        const float d = ram.f32(b + 0x10) * p[0] + ram.f32(b + 0x14) * p[1] + ram.f32(b + 0x18) * p[2] - ram.f32(b + 0x1C);
        const bool neg = d < 0.f;
        ret = neg ? ram.u16(b + 0xE) : ram.u16(b + 0xC);
        b = neg ? ram.u32(b + 4) : ram.u32(b);
    }
    return ret;
}

// True if the segment a->c crosses any leaf that isn't air.
template <class R>
bool segmentHit(const R &ram, uint32_t b, const float a[3], const float c[3], int depth = 0)
{
    if (depth > 64)
        return false;
    if (!b || !ram.ok(b, 32))
        return false;
    const float n[3] = {ram.f32(b + 0x10), ram.f32(b + 0x14), ram.f32(b + 0x18)}, dd = ram.f32(b + 0x1C);
    const float d0 = n[0] * a[0] + n[1] * a[1] + n[2] * a[2] - dd, d1 = n[0] * c[0] + n[1] * c[1] + n[2] * c[2] - dd;
    if (!std::isfinite(d0) || !std::isfinite(d1))
        return false;   // not a plane (memory that isn't a BSP node): both sides would be walked
    const uint32_t front = ram.u32(b), back = ram.u32(b + 4);
    auto side = [&](bool neg, const float p[3], const float q[3]) -> bool {
        const uint32_t kid = neg ? back : front;
        if (kid)
            return segmentHit(ram, kid, p, q, depth + 1);
        return (neg ? ram.u16(b + 0xE) : ram.u16(b + 0xC)) != 0x200;   // leaf
    };
    if (d0 >= 0.f && d1 >= 0.f)
        return side(false, a, c);
    if (d0 < 0.f && d1 < 0.f)
        return side(true, a, c);
    const float t = d0 / (d0 - d1);
    const float mid[3] = {a[0] + (c[0] - a[0]) * t, a[1] + (c[1] - a[1]) * t, a[2] + (c[2] - a[2]) * t};
    return d0 >= 0.f ? (side(false, a, mid) || side(true, mid, c)) : (side(true, a, mid) || side(false, mid, c));
}

// A CONTROL node with collision volumes met by a collection, and the matrix it was drawn with
struct Blocker
{
    M4 m;
    uint32_t node;
};

// True if the segment a -> b (world) crosses a building (volType != 0: node +0xE) or, for a node that hides a building from a camera
// inside it (volType 0), ends inside it. Node: +0xC volume count, +0xE volType, +0x20 BSP volume pointers. The game's own line-of-sight
// test (Scene::ctrlChild).
template <class R>
bool segmentBlocked(const R &ram, const std::vector<Blocker> &blockers, const float a[3], const float b[3])
{
    for (const Blocker &k : blockers)
    {
        const uint32_t nvol = std::min<uint32_t>(ram.u8(k.node + 0xC), 16), vtype = ram.u8(k.node + 0xE);
        if (!ram.ok(k.node, 0x20 + 4 * nvol))
            continue;
        float al[3], bl[3];
        toLocal(k.m, a, al);
        toLocal(k.m, b, bl);
        for (uint32_t i = 0; i < nvol; ++i)
        {
            const uint32_t vol = ram.u32(k.node + 0x20 + 4 * i);
            if (vtype == 0 ? pointLeaf(ram, vol, bl) != 0x200 : segmentHit(ram, vol, al, bl))
                return true;
        }
    }
    return false;
}
}
