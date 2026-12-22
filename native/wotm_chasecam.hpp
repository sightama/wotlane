// ABOUTME: The chase camera of players 5 to 30 (drawing only): pulls the eye toward its monster until no building blocks, and decides what its
// ABOUTME: scene collects (in view or near the monster). Pure; the caller supplies the blocking test (Scene::segmentBlocked); tested in native/tests.
#pragma once

#include <cmath>

namespace wotm::chasecam
{
constexpr int kSeats = 26;   // seats 5 to 30 have one (k 0 to 25): the game's AI monsters, TheGame::m_monsters[4 + k] (past slot 15 on the
                             // past-16 table: wotm_bigfight.hpp monsterEntryAddr)

// The seats the copy draws for thin clients (bit n: seat n): online the server's (the seats thin spectators follow) with `testSeats`
// (WOTM_THIN_SEATS) on top, which measures the copy with more seats followed than the room has thin clients; with no match, `testSeats`
inline unsigned seatsToDraw(bool online, unsigned serverSeats, unsigned testSeats) { return online ? serverSeats | testSeats : testSeats; }

// Moves `eye` along the line to `target` (the monster) until `blocked(target, eye)` is false, then `margin` further in. The eye never
// ends closer than `minDist` (a wall right at the monster leaves the camera there and the building draws transparent, as with the
// game's cameras), and an eye already closer than that stays where it is. `blocked(a, b)`: the segment a -> b crosses a building.
template <class Blocked>
void pullIn(const float target[3], float eye[3], float margin, float minDist, Blocked blocked)
{
    float d[3];
    for (int i = 0; i < 3; ++i)
        d[i] = eye[i] - target[i];
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(len > minDist) || !blocked(target, eye))
        return;
    const auto at = [&](float t, float out[3]) {
        for (int i = 0; i < 3; ++i)
            out[i] = target[i] + d[i] * t;
    };
    float lo = minDist / len, hi = 1.f, p[3];   // lo: the closest allowed (kept even if blocked), hi: blocked
    at(lo, p);
    if (!blocked(target, p))
    {
        for (int step = 0; step < 14; ++step)
        {
            const float mid = 0.5f * (lo + hi);
            at(mid, p);
            (blocked(target, p) ? hi : lo) = mid;
        }
        const float inset = std::fmax(lo - margin / len, minDist / len);
        at(inset, p);
        if (!blocked(target, p))   // not monotonic along the line for a point test (an eye inside a building): keep a point that passed
            lo = inset;
    }
    at(lo, eye);
}

// What a chase camera's scene collects (Scene::chaseView): a sphere in the camera's view, or one reaching the sphere around its monster
// where the eye looks for buildings to stay out of (pullIn's blockers, which the collection records). The view: planes through the eye,
// the vertical half angle from fovy and the horizontal one from the widest screen the frame may be drawn on (a thin spectator's or a
// local player's window), and the plane at the eye (nothing behind it). No far plane: the chase scene draws as far as the stage goes.
// Off (the default): everything is seen.
struct View
{
    bool on = false;
    float eye[3] = {}, planes[5][3] = {};   // inward unit normals through the eye: near (forward), right, left, top, bottom
    float monster[3] = {}, monsterR = 0.f;
};
inline View view(const float eye[3], const float fwd[3], const float up[3], float fovyDeg, float aspect, const float monster[3],
                 float monsterR)
{
    View v;
    const float right[3] = {fwd[1] * up[2] - fwd[2] * up[1], fwd[2] * up[0] - fwd[0] * up[2], fwd[0] * up[1] - fwd[1] * up[0]};
    const float ty = std::tan(fovyDeg * 0.5f * 3.14159265f / 180.f), tx = ty * aspect;
    const float sides[4][2] = {{tx, -1.f}, {tx, 1.f}, {ty, -1.f}, {ty, 1.f}};   // (forward, edge axis) weights
    for (int i = 0; i < 3; ++i)
    {
        v.eye[i] = eye[i], v.monster[i] = monster[i];
        v.planes[0][i] = fwd[i];
        for (int s = 0; s < 4; ++s)
            v.planes[1 + s][i] = sides[s][0] * fwd[i] + sides[s][1] * (s < 2 ? right[i] : up[i]);
    }
    for (auto &n : v.planes)
    {
        const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len > 1e-6f)
            n[0] /= len, n[1] /= len, n[2] /= len;
    }
    v.monsterR = monsterR;
    v.on = true;
    return v;
}
// whether the sphere (world center c, radius r) reaches the sphere around the monster
inline bool nearMonster(const View &v, const float c[3], float r)
{
    const float d[3] = {c[0] - v.monster[0], c[1] - v.monster[1], c[2] - v.monster[2]}, reach = v.monsterR + r;
    return !(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > reach * reach);   // NaN centers are kept
}
// whether the scene keeps the sphere: in view or near the monster
inline bool sees(const View &v, const float c[3], float r)
{
    if (!v.on || nearMonster(v, c, r))
        return true;
    const float d[3] = {c[0] - v.eye[0], c[1] - v.eye[1], c[2] - v.eye[2]};
    for (const auto &n : v.planes)
        if (n[0] * d[0] + n[1] * d[1] + n[2] * d[2] < -r)
            return false;
    return true;
}
}
