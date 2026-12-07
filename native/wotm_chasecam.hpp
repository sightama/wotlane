// ABOUTME: Keeps the chase camera of players 5 to 16 (drawing only) out of buildings: pulls the eye toward its monster until nothing blocks.
// ABOUTME: Pure; the caller supplies the blocking test (Scene::segmentBlocked), used by wotm_framecapture.inc, tested in native/tests.
#pragma once

#include <cmath>

namespace wotm::chasecam
{
constexpr int kSeats = 12;   // seats 5 to 16 have one (k 0 to 11): the game's AI monsters, TheGame::m_monsters[4 + k]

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
}
