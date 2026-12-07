// ABOUTME: How a pad sample turns the modern (orbit) camera, shared by the orbit (wotm_orbit.inc) and a thin player's local camera: the
// ABOUTME: game's right-stick curve, the turn per frame, and the drawn camera turned by the samples the server has not run yet.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "net/wotm_camsettings.hpp"
#include "net/wotm_lockstep.hpp"   // PadState
#include "wotm_freecam.h"          // pose axes
#include "wotm_interp.hpp"         // GameCamera

namespace wotm::orbitturn
{
constexpr float kStickAz = 0.05f;      // the stick's turn per frame at full deflection (~170 degrees/s at 60 frames/s)
constexpr float kStickElev = 0.012f;   // and up or down (~40 degrees/s)
constexpr float kMousePx = 0.0025f;    // the mouse: angle per pixel (~1000 pixels per 140 degrees at sensitivity 5)
constexpr float kElevMin = -0.6f, kElevMax = 0.9f;   // the elevation the stick and mouse add
constexpr float kAngleMin = -0.25f, kAngleMax = 1.45f;   // the camera's elevation angle, base plus added
constexpr float kAimUp = 120.f;        // it aims this far above its pivot (no target locked)

// The game's value of a raw analog axis byte (inputFixAnalogValue, for an analog pad): -127..127, 0 in its dead zone (92 to 162) and
// for +-1. Each step is one float operation, as the game's, so the result is the game's for every byte
inline int analogValue(uint8_t raw)
{
    const float v = static_cast<float>(raw);
    int out = 0;
    if (raw >= 226)
    {
        float f = v - 225.f;
        f = f * 64.f;
        f = f / 30.f;
        f = f + 64.f;
        out = static_cast<int>(f);
        out = out < 128 ? out : 127;
    }
    else if (raw >= 163)
    {
        float f = v - 162.f;
        f = f * 64.f;
        f = f * 0.015625f;
        out = static_cast<int>(f);
        out = out < 65 ? out : 64;
    }
    else if (raw >= 92)
        out = 0;
    else if (raw >= 30)
    {
        float f = 92.f - v;
        f = f * -64.f;
        f = f / 62.f;
        out = static_cast<int>(f);
        out = -65 < out ? out : -64;
    }
    else
    {
        float f = v * 64.f;
        f = f / 30.f;
        f = f + -127.f;
        out = static_cast<int>(f);
        out = -128 < out ? out : -127;
    }
    out = std::clamp(out, -127, 127);
    return std::abs(out) > 1 ? out : 0;
}

// The GamePad's right-stick bytes (0x10..0x13: left, right, up, down) from a sample's raw right stick, as GamePad::loadPadInputs makes
// them: twice the axis value, on the side it leans (stick up is a raw value below the middle)
struct StickBytes
{
    uint8_t left = 0, right = 0, up = 0, down = 0;
};
inline StickBytes stickBytes(uint8_t rx, uint8_t ry)
{
    StickBytes b;
    const int x = 2 * analogValue(rx), y = 2 * analogValue(ry);
    (x < 0 ? b.left : b.right) = static_cast<uint8_t>(std::abs(x));
    (y < 0 ? b.up : b.down) = static_cast<uint8_t>(std::abs(y));
    return b;
}

// The orbit's right stick (x right, y up, -1..1) from those bytes, past its radial dead zone (an idle pad's slack turned nothing)
inline void stick(const StickBytes &b, float &x, float &y)
{
    x = (float(b.right) - float(b.left)) / 255.f;
    y = (float(b.up) - float(b.down)) / 255.f;
    const float mag = std::sqrt(x * x + y * y);
    const float scale = mag > 0.2f ? std::min(1.f, (mag - 0.2f) / 0.8f) / mag : 0.f;
    x *= scale;
    y *= scale;
}

// The player's sensitivity (CAMERA tab: 5 = 1x, each point 20%), and its vertical sign
inline float sensitivity(const camsettings::Settings &cam) { return float(std::clamp(cam.sens, 1, 10)) * 0.2f; }
inline float verticalSensitivity(const camsettings::Settings &cam) { return cam.invertY ? -sensitivity(cam) : sensitivity(cam); }

// One frame's elevation from the stick (y up, scaled) and from the mouse (pixels, scaled: kMousePx and the sensitivity)
inline float stickElevation(float elev, float sy) { return std::clamp(elev - sy * kStickElev, kElevMin, kElevMax); }
inline float mouseElevation(float elev, float my) { return std::clamp(elev + my, kElevMin, kElevMax); }

// What the server's copy reports with a seat's frame (wotm_thin.inc): whether its orbit turns that seat's camera from the stick and
// mouse (no target locked, not sliding in), the last net frames whose stick and mouse it ran, and its state after them
struct Report
{
    uint8_t on = 0;
    uint32_t stickFrame = 0, mouseFrame = 0;
    float pivot[3] = {};
    float elev = 0.f;   // the elevation the stick and mouse added
    float base = 0.f;   // the POV's own elevation angle
    float az = 0.f;     // its angle (heading from the pivot to the camera): what a thin player's turn adds to (its own check)
};

// The turn of the samples a player sent that the copy had not run when it drew its frame: the angle added and the elevation then
struct Ahead
{
    float az = 0.f;
    float elev = 0.f;
};

// `frames[i]` is the net frame `samples[i]` fills, in order. The settings are each sample's own (a net match without them: the defaults)
inline Ahead ahead(const Report &r, const uint32_t *frames, const wotm_net::PadState *samples, size_t n)
{
    Ahead a;
    a.elev = r.elev;
    if (!r.on)
        return a;
    for (size_t i = 0; i < n; ++i)
    {
        const camsettings::Settings cam = camsettings::resolve(samples[i].cam, camsettings::Settings{});
        if (frames[i] > r.stickFrame)
        {
            float sx = 0.f, sy = 0.f;
            stick(stickBytes(samples[i].rx, samples[i].ry), sx, sy);
            sx *= sensitivity(cam);
            sy *= verticalSensitivity(cam);
            a.elev = stickElevation(a.elev, sy);
            a.az += sx * kStickAz;
        }
        if (frames[i] > r.mouseFrame && (samples[i].mouseX != 0 || samples[i].mouseY != 0))
        {
            const float mx = float(samples[i].mouseX) * (kMousePx * sensitivity(cam));
            const float my = float(samples[i].mouseY) * (kMousePx * verticalSensitivity(cam));
            a.elev = mouseElevation(a.elev, my);
            a.az += mx;
        }
    }
    return a;
}

// The change of the camera's elevation angle `a` makes (the angle is clamped as the orbit's)
inline float elevationTurn(const Report &r, const Ahead &a)
{
    return std::clamp(r.base + a.elev, kAngleMin, kAngleMax) - std::clamp(r.base + r.elev, kAngleMin, kAngleMax);
}
// whether `a` turns the drawn camera at all
inline bool turns(const Report &r, const Ahead &a) { return r.on && (a.az != 0.f || elevationTurn(r, a) != 0.f); }

// The drawn camera turned by `a`: around the vertical axis through the pivot by the angle (the orbit's az is the heading from the pivot
// to the camera), then up or down around the pivot by the change of the elevation angle, at the same distance, its pitch following the
// point it aims at. No turn: the camera as it was
inline GameCamera turned(const GameCamera &c, const Report &r, const Ahead &a)
{
    const float de = elevationTurn(r, a);
    if (!c.ok || !turns(r, a))
        return c;
    WotmFreeCamPose p;
    p.heading = std::atan2(c.fwd[0], c.fwd[1]) + a.az;
    p.pitch = std::asin(std::clamp(c.fwd[2], -1.f, 1.f));
    const float x = c.pos[0] - r.pivot[0], y = c.pos[1] - r.pivot[1], z = c.pos[2] - r.pivot[2];
    const float ca = std::cos(a.az), sa = std::sin(a.az);
    float rx = x * ca + y * sa, ry = y * ca - x * sa;
    const float horiz = std::sqrt(rx * rx + ry * ry), len = std::sqrt(horiz * horiz + z * z);
    const float e = std::atan2(z, horiz) + de;
    const float horizNow = len * std::cos(e), zNow = len * std::sin(e);
    if (horiz > 1e-3f)
        rx *= horizNow / horiz, ry *= horizNow / horiz;
    auto aimPitch = [](float h, float up) { return std::atan2(kAimUp - up, std::max(h, 1.f)); };
    p.pitch = std::clamp(p.pitch + aimPitch(horizNow, zNow) - aimPitch(horiz, z), -1.5f, 1.5f);
    p.pos[0] = r.pivot[0] + rx, p.pos[1] = r.pivot[1] + ry, p.pos[2] = r.pivot[2] + zNow;
    GameCamera out = c;
    float right[3];
    wotmFreeCamAxes(p, right, out.fwd, out.up);
    for (int i = 0; i < 3; ++i)
        out.pos[i] = p.pos[i];
    return out;
}
} // namespace wotm::orbitturn
