// ABOUTME: How a pad sample turns the modern (orbit) camera, shared by the orbit (wotm_orbit.inc) and a thin player's local camera
// ABOUTME: (wotm_orbitahead.hpp): the game's right-stick curve, the orbit's dead zone, sensitivity, turn per frame and limits.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "net/wotm_camsettings.hpp"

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
} // namespace wotm::orbitturn
