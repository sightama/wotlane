// ABOUTME: The Mecha ("kind": "mecha", the final boss's robot as a monster; MODS.md, "Mecha"): its guest block for the game structures
// ABOUTME: the game's functions use, and its shield and turret rules as pure functions over a state that goes in every rollback snapshot.
#pragma once

#include "wotm_detmath.hpp"
#include "wotm_guestmem.hpp"
#include "wotm_orbitturn.hpp"   // kMousePx: the mouse turns the aim as it turns the orbit camera
#include "wotm_stagemap.hpp"   // kReserve: the block sits above the stage map reserve

#include <cmath>
#include <cstdint>

namespace wotm::mecha
{
// ---- The guest block (in the top-of-RAM page, the same address with 64 and 128 MB, inside the rollback snapshot's range). Per Mecha:
// 6 _animHandle (shield 0 down, 1 up, 2 glow; laser; turret turn and tilt), 2 AnimBlend (0x68, the turret's), a HurtHistory (0x84,
// buildings and objects hit) and the FinalBossSound the sound functions take as `this` (only +4, the laser loop's handle, is used);
// then 0x80 of scratch for the calls' vectors and line-of-sight result.
constexpr int kMaxMechas = 2;
constexpr uint32_t kStride = 0x1C0, kScratchSize = 0x80;
constexpr uint32_t kBlock = guestmem::kLayoutTop - 0xD00u;
constexpr uint32_t kScratch = kBlock + kMaxMechas * kStride, kBlockEnd = kScratch + kScratchSize;
static_assert(kBlock >= guestmem::kQuadViewDefsEnd, "above split4's quadrant ViewDefs");
static_assert(kBlockEnd <= guestmem::kFontText, "below modes4's font text");
static_assert(kBlock >= stagemap::kReserve + stagemap::kReserveSize, "above the stage map reserve");

constexpr uint32_t handle(int slot, int k) { return kBlock + kStride * uint32_t(slot) + 0x10u * uint32_t(k); }
constexpr uint32_t blend(int slot, int j) { return kBlock + kStride * uint32_t(slot) + 0x60u + 0x68u * uint32_t(j); }
constexpr uint32_t hurt(int slot) { return kBlock + kStride * uint32_t(slot) + 0x130u; }
constexpr uint32_t sound(int slot) { return kBlock + kStride * uint32_t(slot) + 0x1B4u; }
static_assert(hurt(0) + 0x84u == sound(0) && sound(0) + 0xCu == kBlock + kStride, "the stride holds the 4 parts");
// scratch: the line of sight's from and to, its _hdResult (0x30), a direction, the point hit, an effect's position
constexpr uint32_t kFrom = kScratch, kTo = kScratch + 0x10u, kResult = kScratch + 0x20u, kDir = kScratch + 0x50u, kPoint = kScratch + 0x60u,
                   kFxAt = kScratch + 0x70u;

// ---- Rules (FinalBoss::updateMecha's rhythm). With the shield up it takes kShieldDamage of the damage and may fire; after a shot the
// shield drops for kShieldDownFrames (full damage, no laser) and then raises (kShieldRaiseFrames until the glow loop).
constexpr uint32_t kShieldDownFrames = 240, kShieldRaiseFrames = 30;
constexpr float kShieldDamage = 0.25f;
constexpr float kLaserLen = 4000.f;   // the beam's length
constexpr float kLaserDamage = 0.4f, kLaserPush = 6.f, kBuildingCredit = 0.3f;   // per frame (the boss: 0.5 / 5 / 0.16)
constexpr float kPi = 3.14159265f;

// One Mecha's host state (a frame is a Monster::update call of it). No padding: a snapshot compares these bytes.
struct Mecha
{
    uint32_t m = 0, ep = 0;           // the monster and its root node (another load: the handles are taken again)
    uint32_t tick = 0, until = 0, raise = 0;   // its frames; when the shield comes back up; when it ends raising (0 = not raising)
    float yaw = 0.5f, pitch = 0.5f;   // the turret blends' percents (0.5 = to the front)
    uint32_t lastTarget = 0;          // the last monster the beam hit (its impact loop is stopped at the end)
    uint32_t hitMon = 0, hitObj = 0;  // frames of the burst on a monster and on objects (log)
    float dealt = 0.f;                // health the burst took from monsters (log)
    float aimHead = 0.f, aimPitch = 0.f;   // a player's aim during the laser (heading and pitch, radians; the turret camera)
    float camW = 0.f;                 // the turret camera's weight (0 = the game's camera, 1 = the turret's)
    float gunR = 0.f;                 // the mouth's distance from the body's axis, eased (the turret camera's eye)
    uint8_t down = 0, fired = 0, wasTazer = 0, aiming = 0;   // aiming: a player aims this laser (aimHead, aimPitch)
};
static_assert(sizeof(Mecha) == 16 * 4, "no padding");

// A Mecha taking slot `s` for monster `m` (root node `ep`): the shield starts raising
inline void start(Mecha &s, uint32_t m, uint32_t ep)
{
    s = Mecha{};
    s.m = m;
    s.ep = ep;
    s.raise = kShieldRaiseFrames;
}

inline float damageScale(const Mecha &s) { return s.down ? 1.f : kShieldDamage; }
inline bool canFire(const Mecha &s) { return !s.down; }

// What a frame asks of the game: the charge sound, the end of the beam's loops, the shield going down (and its sound), up again, and
// the glow loop once it is up
struct Step
{
    bool ready = false, stopLaser = false, shieldDown = false, shieldUp = false, glow = false;
};
// One frame of Mecha `s`; inTazer: it is in the special's state (StateUltraTazer: charge, burst, shut down)
inline Step step(Mecha &s, bool inTazer)
{
    Step o;
    const uint32_t now = ++s.tick;
    o.ready = !s.wasTazer && inTazer;
    o.stopLaser = s.wasTazer && !inTazer;
    if (o.stopLaser && s.fired)
    {
        o.shieldDown = true;
        s.down = 1;
        s.fired = 0;
        s.raise = 0;
        s.until = now + kShieldDownFrames;
    }
    if (s.down && int32_t(now - s.until) >= 0)
    {
        o.shieldUp = true;
        s.down = 0;
        s.raise = now + kShieldRaiseFrames;
    }
    if (s.raise && int32_t(now - s.raise) >= 0)
    {
        o.glow = true;
        s.raise = 0;
    }
    s.wasTazer = inTazer ? 1 : 0;
    if (!inTazer)
        s.aiming = 0;
    return o;
}

// An angle brought into [-pi, pi]
inline float wrapPi(float a)
{
    while (a > kPi)
        a -= 2.f * kPi;
    while (a < -kPi)
        a += 2.f * kPi;
    return a;
}
// The heading (0 = +y, positive toward +x, the game's _cs rot.z) and pitch (up) of a direction, such as a _cs's forward row
inline void headingPitch(const float *d, float &heading, float &pitch)
{
    heading = detmath::atan2f(d[0], d[1]);
    pitch = detmath::atan2f(d[2], std::sqrt(d[0] * d[0] + d[1] * d[1]));
}

// The turret's blend percents for a unit direction `dir` from a body facing `body` (heading, radians): the turn relative to the body
// (0.5 = ahead, a full turn = 1) and the tilt (0.5 - pitch / pi, the boss's formula)
inline void turretTarget(const float *dir, float body, float &yaw, float &pitch)
{
    float heading, up;
    headingPitch(dir, heading, up);
    yaw = wrapPi(heading - body) / (2.f * kPi) + 0.5f;
    pitch = 0.5f - up / kPi;
}
// During the burst the turret goes 60% of the way to the aim each frame
inline void turretToward(Mecha &s, float yaw, float pitch)
{
    s.yaw += (yaw - s.yaw) * 0.6f;
    s.pitch += (pitch - s.pitch) * 0.6f;
}
// Outside it the turret returns to the front by 15% a frame, snapping there when close; false when it is already there
inline bool turretRelax(Mecha &s)
{
    if (s.yaw == 0.5f && s.pitch == 0.5f)
        return false;
    s.yaw += (0.5f - s.yaw) * 0.15f;
    s.pitch += (0.5f - s.pitch) * 0.15f;
    if (std::fabs(s.yaw - 0.5f) < 0.002f && std::fabs(s.pitch - 0.5f) < 0.002f)
        s.yaw = s.pitch = 0.5f;
    return true;
}
// With nobody to aim at: kLaserLen ahead of `mouth` along the body's heading, 400 below it
inline void aimAhead(const float *mouth, float heading, float *aim)
{
    aim[0] = mouth[0] + detmath::sinf(heading) * kLaserLen;
    aim[1] = mouth[1] + detmath::cosf(heading) * kLaserLen;
    aim[2] = mouth[2] - 400.f;
}

// ---- A player's aim during the laser (the turret camera). Every input is the player's own: the GamePad's sticks, the mouse motion and
// the camera settings that travel in their per-frame input (wotm_mechacam.inc), so every PC aims a player's laser alike.
constexpr float kAimYawRate = 0.03f, kAimPitchRate = 0.022f;   // radians per frame at full tilt and sensitivity 5
constexpr float kAimPitchMin = -1.1f, kAimPitchMax = 0.35f;
constexpr float kCamUp = 220.f, kCamRate = 1.f / 12.f;          // the eye above the mouth; the camera eases in and out in 12 frames

inline void aimClamp(Mecha &s)
{
    s.aimHead = wrapPi(s.aimHead);
    s.aimPitch = std::fmin(kAimPitchMax, std::fmax(kAimPitchMin, s.aimPitch));
}
// The aim starts where the game camera looked (`fwd`, its forward row), a little lower
inline void aimStart(Mecha &s, const float *fwd)
{
    headingPitch(fwd, s.aimHead, s.aimPitch);
    s.aimPitch -= 0.1f;
    s.aiming = 1;
    aimClamp(s);
}
// One frame of the stick (x right, y up, past its dead zone: wotm::orbitturn::stick); sens and vsens: the player's sensitivity (5 = 1) and its vertical one
// (negative with the axis inverted), wotm::orbitturn::sensitivity and verticalSensitivity
inline void aimStick(Mecha &s, float sx, float sy, float sens, float vsens)
{
    s.aimHead += sx * kAimYawRate * sens;
    s.aimPitch += sy * kAimPitchRate * vsens;
    aimClamp(s);
}
// One frame of the mouse (pixels; y down): up looks up, like the stick
inline void aimMouse(Mecha &s, float mx, float my, float sens, float vsens)
{
    s.aimHead += mx * orbitturn::kMousePx * sens;
    s.aimPitch -= my * orbitturn::kMousePx * vsens;
    aimClamp(s);
}
// The aim's unit direction
inline void aimDir(const Mecha &s, float *dir)
{
    const float cp = detmath::cosf(s.aimPitch);
    dir[0] = detmath::sinf(s.aimHead) * cp;
    dir[1] = detmath::cosf(s.aimHead) * cp;
    dir[2] = detmath::sinf(s.aimPitch);
}

// The turret camera eases toward the turret's pose while a player aims (`on`) and back to the game's after
inline void camStep(Mecha &s, bool on) { s.camW = std::fmin(1.f, std::fmax(0.f, s.camW + (on ? kCamRate : -kCamRate))); }
inline float camWeight(const Mecha &s) { return s.camW * s.camW * (3.f - 2.f * s.camW); }
inline float reticle(const Mecha &s) { return std::fmin(1.f, std::fmax(0.f, (camWeight(s) - 0.6f) / 0.4f)); }
// The mouth's distance from the body's axis (it turns with the turret, so the eye would sway): the first frame whole, then 10% a frame
inline void gunRadius(Mecha &s, const float *body, const float *mouth)
{
    const float r = std::sqrt((mouth[0] - body[0]) * (mouth[0] - body[0]) + (mouth[1] - body[1]) * (mouth[1] - body[1]));
    s.gunR = s.gunR > 0.f ? s.gunR + (r - s.gunR) * 0.1f : r;
}
// The turret camera's eye: on the aim's side of the body's axis at the gun's radius, kCamUp above the mouth. The player's beam goes
// along aimDir from it, so the screen's center is where it lands.
inline void laserEye(const Mecha &s, const float *body, const float *mouth, float *eye)
{
    eye[0] = body[0] + detmath::sinf(s.aimHead) * s.gunR;
    eye[1] = body[1] + detmath::cosf(s.aimHead) * s.gunR;
    eye[2] = mouth[2] + kCamUp;
}
}
