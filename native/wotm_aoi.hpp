// ABOUTME: A thin frame's area of interest (WOTM_THIN_AOI): a sphere around the seat's camera, and the frame cut to it (moving things,
// ABOUTME: sprites, shadows and particle systems past it stay out, the seat's own monster never). Pure; used by wotm_thin.inc, tested in native/tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace wotm::aoi
{
// A sphere around a camera; `on` false: no area, everything is inside (also for a camera position that is no number)
struct Area
{
    bool on = false;
    float center[3] = {};
    float radius = 0.f;
    // a position that is no number (a sprite's packed bits, a broken matrix) says nothing about where the thing is: kept
    // `pad`: how far the thing reaches past its position (a sprite's half size, a shadow's extent)
    bool contains(const float p[3], float pad = 0.f) const
    {
        if (!on || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return true;
        const float dx = p[0] - center[0], dy = p[1] - center[1], dz = p[2] - center[2];
        const float r = radius + (std::isfinite(pad) && pad > 0.f ? pad : 0.f);
        return dx * dx + dy * dy + dz * dz <= r * r;
    }
};
inline Area around(const float center[3], float radius)
{
    Area a;
    a.on = radius > 0.f && std::isfinite(center[0]) && std::isfinite(center[1]) && std::isfinite(center[2]);
    std::memcpy(a.center, center, sizeof a.center);
    a.radius = radius;
    return a;
}
// WOTM_THIN_AOI: the radius in world units; unset, 0, negative or not a number: no area
inline float radiusFrom(const char *text)
{
    if (!text || !*text)
        return 0.f;
    char *end = nullptr;
    const float r = std::strtof(text, &end);
    return end != text && std::isfinite(r) && r > 0.f ? r : 0.f;
}
// The radius a frame is cut to: WOTM_THIN_AOI_BIGMAP's (`bigMap`) while the big-map gate is on and it is set, else WOTM_THIN_AOI's
// (`stock`); 0: none. A world with big-map cities among stock ones cuts only its big-map fights' streams
inline float radiusFor(float stock, float bigMap, bool bigMapOn) { return bigMapOn && bigMap > 0.f ? bigMap : stock; }

// Any of a particle system's `n` positions, 16 bytes each from `at` in the particle RAM (x, y, z, w), inside the area. Positions that
// fall outside the RAM, or a null pointer for them (below 0x1000), are kept (nothing to judge by)
inline bool anyParticleInside(const Area &a, const uint8_t *ram, size_t size, uint32_t at, int n)
{
    if (n <= 0)
        return false;
    if (at < 0x1000 || uint64_t(at) + 16u * uint64_t(n) > size)
        return true;
    for (int i = 0; i < n; ++i)
    {
        float p[3];
        std::memcpy(p, ram + at + 16u * uint32_t(i), sizeof p);
        if (a.contains(p))
            return true;
    }
    return false;
}

// What a cut left out of a frame
struct Dropped
{
    size_t items = 0, sprites = 0, shadows = 0, fx = 0;
};

// The frame `f` (a wotm::Snapshot, or anything with its fields) cut to the area: the world's draw items of an object (_cs; by the matrix's
// translation), sprites (by their position and half size), shadows (by their origin and extent; their casters go with them) and particle
// systems for which `inside(system, area)` is false. The stage's own items (no _cs) stay, as do the sky and every screen list: the stage
// is the map a thin client would hold once. So do the seat's own monster's items and shadow (`ownCs`, its _cs; 0: none): a throw can put
// it past the radius from its chase camera
template <class Frame, class Inside> Dropped cut(Frame &f, const Area &a, Inside inside, uint32_t ownCs = 0)
{
    Dropped d;
    if (!a.on)
        return d;
    auto drop = [](auto &v, auto out) {
        const size_t before = v.size();
        v.erase(std::remove_if(v.begin(), v.end(), out), v.end());
        return before - v.size();
    };
    d.items = drop(f.items, [&](const auto &i) { return i.cs != 0 && (ownCs == 0 || i.cs != ownCs) && !a.contains(i.m.m[3]); });
    d.sprites = drop(f.sprites, [&](const auto &s) { return !a.contains(s.pos, 0.5f * s.size); });
    d.shadows = drop(f.shadows, [&](const auto &s) { return (ownCs == 0 || s.shadowCs != ownCs) && !a.contains(s.origin, s.extent); });
    d.fx = drop(f.fx, [&](const auto &s) { return !inside(s, a); });
    return d;
}
}   // namespace wotm::aoi
