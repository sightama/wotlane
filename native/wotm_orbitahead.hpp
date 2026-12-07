// ABOUTME: A thin player's local camera (wotm_thin.inc): the report of the copy's orbit with each frame of a seat, the turn of the inputs
// ABOUTME: the copy had not run when it drew it, and the drawn camera turned by that. Drawing only: the turn per input is wotm_orbitturn.hpp's.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

#include "net/wotm_camsettings.hpp"
#include "net/wotm_lockstep.hpp"   // PadState
#include "wotm_freecam.h"          // pose axes
#include "wotm_interp.hpp"         // GameCamera
#include "wotm_orbitturn.hpp"

namespace wotm::orbitturn
{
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
    uint32_t epoch = 0; // changes when the orbit sets its angle and elevation other than by turning (a restart, a cut, another camera's)
};

// The turn of the samples a player sent that the copy had not run when it drew its frame: the angle added and the elevation then
struct Ahead
{
    float az = 0.f;
    float elev = 0.f;
};

// `frames[i]` is the net frame `samples[i]` fills, in order. The settings are each sample's own (a net match without them: the defaults).
// The stick of frames up to `stickTo` and the mouse of frames up to `mouseTo` (another report's: between())
inline Ahead ahead(const Report &r, const uint32_t *frames, const wotm_net::PadState *samples, size_t n, uint32_t stickTo = 0xFFFFFFFFu,
                   uint32_t mouseTo = 0xFFFFFFFFu)
{
    Ahead a;
    a.elev = r.elev;
    if (!r.on)
        return a;
    for (size_t i = 0; i < n; ++i)
    {
        const camsettings::Settings cam = camsettings::resolve(samples[i].cam, camsettings::Settings{});
        if (frames[i] > r.stickFrame && frames[i] <= stickTo)
        {
            float sx = 0.f, sy = 0.f;
            stick(stickBytes(samples[i].rx, samples[i].ry), sx, sy);
            sx *= sensitivity(cam);
            sy *= verticalSensitivity(cam);
            a.elev = stickElevation(a.elev, sy);
            a.az += sx * kStickAz;
        }
        if (frames[i] > r.mouseFrame && frames[i] <= mouseTo && (samples[i].mouseX != 0 || samples[i].mouseY != 0))
        {
            const float mx = float(samples[i].mouseX) * (kMousePx * sensitivity(cam));
            const float my = float(samples[i].mouseY) * (kMousePx * verticalSensitivity(cam));
            a.elev = mouseElevation(a.elev, my);
            a.az += mx;
        }
    }
    return a;
}

// The inputs the copy runs for a seat past its report `r`, for ahead(): the seat's sealed ones up to `sealedEnd` (`sealed(frame)`; a
// sample that came late landed on a later frame, merged, and a missing one repeated the stick), then the player's own samples past them
// (`sent`: the net frame each fills, oldest first). At most kAheadMax frames back from `sealedEnd` (a copy that far behind is no camera
// to turn)
constexpr uint32_t kAheadMax = 256;
template <class Sealed>
void inputsAhead(const Report &r, uint32_t sealedEnd, Sealed &&sealed, const std::deque<std::pair<uint32_t, wotm_net::PadState>> &sent,
                 std::vector<uint32_t> &frames, std::vector<wotm_net::PadState> &inputs)
{
    frames.clear(), inputs.clear();
    uint32_t from = std::min(r.stickFrame, r.mouseFrame) + 1u;
    if (sealedEnd > kAheadMax)
        from = std::max(from, sealedEnd - kAheadMax);
    for (uint32_t frame = from; frame < sealedEnd; ++frame)
        frames.push_back(frame), inputs.push_back(sealed(frame));
    for (const auto &[frame, sample] : sent)
        if (frame >= sealedEnd)
            frames.push_back(frame), inputs.push_back(sample);
}

// The turn the copy made from report `r1` to report `r2` of a later frame, by the sealed inputs it ran between them, as ahead() makes
// it: r1.az plus its angle and its elevation are r2's when ahead() turns as the orbit does (a thin player's check of its own math)
template <class Sealed> Ahead between(const Report &r1, const Report &r2, Sealed &&sealed)
{
    std::vector<uint32_t> frames;
    std::vector<wotm_net::PadState> inputs;
    inputsAhead(r1, std::max(r2.stickFrame, r2.mouseFrame) + 1u, sealed, {}, frames, inputs);
    return ahead(r1, frames.data(), inputs.data(), frames.size(), r2.stickFrame, r2.mouseFrame);
}

// The change of the camera's elevation angle `a` makes (the angle is clamped as the orbit's)
inline float elevationTurn(const Report &r, const Ahead &a)
{
    return std::clamp(r.base + a.elev, kAngleMin, kAngleMax) - std::clamp(r.base + r.elev, kAngleMin, kAngleMax);
}
// A thin player draws at most this far ahead of the copy's camera, in angle and in elevation angle, and the copy collects a followed
// seat's view that much wider (leadWidening): early in a fight the copy's frames lag, and the lead would grow past what it collected
constexpr float kLeadMax = 0.35f;   // ~20 degrees

// `a` with its lead held within kLeadMax (the angle, and the elevation angle as elevationTurn measures it)
inline Ahead capped(const Report &r, const Ahead &a)
{
    Ahead c = a;
    c.az = std::clamp(a.az, -kLeadMax, kLeadMax);
    const float eServer = std::clamp(r.base + r.elev, kAngleMin, kAngleMax);
    const float de = std::clamp(r.base + a.elev, kAngleMin, kAngleMax) - eServer;
    if (de > kLeadMax)
        c.elev = eServer + kLeadMax - r.base;
    else if (de < -kLeadMax)
        c.elev = eServer - kLeadMax - r.base;
    return c;
}

// The factor a followed seat's view's culling width takes (Scene::wide) so that view turned kLeadMax either way still finds what was
// collected: `halfTan` is the tangent of the view's half-width angle (its half-width over its focal length). The angle grows short of
// straight sideways at most; the culling only ever gets wider
inline float leadWidening(float halfTan)
{
    if (!(halfTan > 0.f))
        return 1.f;
    const float half = std::min(std::atan(halfTan) + kLeadMax, 1.48f);
    return std::max(1.f, std::tan(half) / halfTan);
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
