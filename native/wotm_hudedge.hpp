// ABOUTME: How far the HUD (health and power bars, the WINS text) moves to reach the edge of a window wider than 4:3. Pure; used by
// ABOUTME: Scene::drawHudAtEdges and Scene::drawQuads (wotm_native.hpp) and the font hooks, tested in native/tests.
#pragma once

#include <cstdint>

#include "wotm_chasecam.hpp"

namespace wotm::hudedge
{
// The view a bar being built belongs to: a game view 0 to 3, or a pad seat's chase view 4 to 29 (players 5 to 30, emitChaseHud); a
// bar is drawn when it is the local view's
inline int barView(int view)
{
    constexpr int kLast = 4 + chasecam::kSeats - 1;   // seat 30's chase view
    return view < 0 ? 0 : view > kLast ? kLast : view;
}

// `half43` read off a view's projection (m0, m5: its x and y scales): the half-width of the 4:3 picture the game placed the HUD for,
// in NDC. `viewAspect` is the aspect the view has in the game (ViewCtx::aspect: 4/3 for a full view, 8/3 for the 3-player strip, which
// is as wide as the screen and half as tall), so the strip's 4:3 band comes out 1 / wide like a full view's.
inline float half43(float m0, float m5, float viewAspect)
{
    return m5 != 0.f ? m0 * viewAspect / m5 : 1.f;
}

// The game places the HUD for a 4:3 picture whose half-width is `half43` of the view's (1 = a 4:3 view). Returns the move in NDC
// (the view spans -1..1) that takes an element by the extra width to its edge: the left one when `right` is false. A 4:3 or narrower
// view (split-screen halves) returns 0, as the game placed it.
inline float shift(float half43, bool right)
{
    if (half43 >= 0.999f)
        return 0.f;
    return (right ? 1.f : -1.f) * (1.f - half43);
}

// The x Hud::drawHealthIcon gives ScreenPolys::addPoly for the icon: the projected GS x less the poly origin of the HUD's view, 2048
// for the HUD on view 1 with 2 monsters and no unified view (retail: the right split-screen half, viewDef center 2208 and width
// 320), 1728 for any other. With one full view per player (wotm_multi.inc) that HUD's view is full screen, whose origin is 1728
// like view 0's, and the icon lands 320 GS px left of the monster: `rightHalfOrigin` puts the difference back.
inline int healthIconX(int x, bool rightHalfOrigin)
{
    return rightHalfOrigin ? x + (2048 - 1728) : x;
}

// WOTM_LOCALPLAYER with the screen in quadrants: the local player's view (`left`, `top`, `w` x `h` on the 640 x 224 game screen) fills
// the whole screen, and the enemy bars block drawn at `cx`, `cy` in that view moves by (`dx`, `dy`) to where the view's enlargement puts
// its center. The center is the one the block is drawn at, after the quadrant corrections (the right column's x and the bottom row's y
// applied twice by the game, taken back); the game's raw icon center would land the block 320 px to the right or a row down. A full
// view (one view per player) moves nothing.
inline void barsToFullShift(float left, float top, float w, float h, float cx, float cy, float &dx, float &dy)
{
    dx = w > 0.f ? (cx - left) * 640.f / w - cx : 0.f;
    dy = h > 0.f ? (cy - top) * 224.f / h - cy : 0.f;
}

// Where the 3-player strip's HUD bar goes in the game (view 2, 640 x 112). Hud::update puts the bar `p` in front of the camera with
// the camera at `t` and `ax` its right, forward and up axes, for the quadrant projection (screen distance `fq`); the strip's is `fs`.
// The bar moves to depth * fs / fq (its on-screen size goes back to the quadrant's) and 160 GS pixels to the left (where it would be
// in the left quadrant of a 4:3 window). No window width goes in: the result is game state every PC must have the same, and a wider
// window adds its offset when drawing (stripBarShift). False if the bar isn't in front of the camera.
inline bool stripBarPosition(const float p[3], const float t[3], const float ax[3][3], float fq, float fs, float out[3])
{
    float l[3] = {};   // right, forward, up
    for (int r = 0; r < 3; ++r)
        for (int i = 0; i < 3; ++i)
            l[r] += ax[r][i] * (p[i] - t[i]);
    if (!(l[1] > 0.f))
        return false;
    const float right = l[0] - 160.f / fq * l[1], depth = l[1] * fs / fq;
    for (int i = 0; i < 3; ++i)
        out[i] = t[i] + ax[0][i] * right + ax[1][i] * depth + ax[2][i] * l[2];
    return true;
}

// The strip's bar on a window wider than 4:3 (`half43` as in shift): the extra offset the bar's left quadrant would have there, in NDC.
// Half of what the HUD's left side moves to reach the edge; 0 for a 4:3 or narrower view.
inline float stripBarShift(float half43)
{
    return shift(half43, false) * 0.5f;
}

// The text that goes to the edge: Hud::update sprintfs "WINS n" into two buffers in Hud's .rodata (no symbol in the ELF: the left one
// and the right one) and passes them to fontSpritePrint(Right)XY as the string
inline bool isWinsText(uint32_t str)
{
    str &= 0x1FFFFFFFu;
    return str == 0x006EA920u || str == 0x006EA938u;
}
}
