// ABOUTME: A custom monster's own move rules from monster.json ("rootTurn", "fallBlend", "landOnTouch"; MODS.md, "Custom monsters") as
// ABOUTME: pure functions over a fixed per-slot state that goes in every rollback snapshot (the hooks are in runtime/wotm_custom.inc).
#pragma once

#include "wotm_bigfight.hpp"   // kMaxSlots: a row per slot of a past-16 fight

#include <algorithm>
#include <cstdint>
#include <vector>

namespace wotm::custommoves
{
// ---- "rootTurn": {"<animation>": [degrees...]}: how far the character turns during the animation, one entry per frame, cumulative from
// its first frame. The animation itself carries no turn, so the game turns the monster (its heading) by the curve instead.

// The curve at `pct` (0..1 of the animation), linear between entries
inline float turnAt(const std::vector<float> &t, float pct)
{
    if (t.size() < 2)
        return t.empty() ? 0.f : t[0];
    const float x = std::min(1.f, std::max(0.f, pct)) * float(t.size() - 1);
    const size_t i = std::min<size_t>(size_t(x), t.size() - 2);
    return t[i] + (t[i + 1] - t[i]) * (x - float(i));
}

// One monster's memory: the percent each turning animation had on the previous frame (id 0 = a free entry)
constexpr int kTurnAnims = 8;
struct TurnRow
{
    int16_t id[kTurnAnims];
    float pct[kTurnAnims];
};

// Degrees to add to the heading this frame for animation `id`: the curve's change since the previous frame (from the start when it
// restarted or was not seen running before). A stopped animation is forgotten. With the row full, a new animation turns nothing.
inline float turnStep(TurnRow &row, int id, bool running, float pct, const std::vector<float> &curve)
{
    int at = -1, free = -1;
    for (int i = 0; i < kTurnAnims; ++i)
    {
        if (row.id[i] == id)
            at = i;
        else if (free < 0 && row.id[i] == 0)
            free = i;
    }
    if (!running)
    {
        if (at >= 0)
            row.id[at] = 0, row.pct[at] = 0.f;
        return 0.f;
    }
    const float prev = at >= 0 && pct >= row.pct[at] ? row.pct[at] : 0.f;
    if (at < 0)
    {
        if (free < 0)
            return 0.f;
        at = free;
        row.id[at] = int16_t(id);
    }
    row.pct[at] = pct;
    return turnAt(curve, pct) - turnAt(curve, prev);
}

// ---- "fallBlend" and "landOnTouch": the jump's layers (StateJump). From the peak (sub 6 and 8) the game keeps the rise layer (animation
// 33) over the fall (34), weighted by the vertical speed; "fallBlend": N fades it out over N frames (0 = cut). Near the ground, still in
// the air (sub 8), the game shows the landing layer (35) held on its first frame; "landOnTouch" hides it there and shows it whole on
// touchdown (sub 9).
struct FallFade
{
    uint32_t state;   // the StateJump this row follows (0 = free)
    uint32_t sub;     // its sub-state on the previous frame
    uint32_t n;       // frames since the peak
    float w0;         // the rise layer's weight at the peak
};
struct JumpOut
{
    bool setRise = false;   // write `rise` as the rise layer's weight
    float rise = 0.f;
    bool setLand = false;   // write `land` as the landing layer's weight
    float land = 0.f;
    bool fallStarted = false, landed = false;   // for the log
};
// One frame after StateJump::update. `rise` is the weight the game just wrote; `still` whether the jump is still the monster's state
// (landing fast, the game goes to Run in the same frame and has already ramped the layer out: shown again it would stay forever).
inline JumpOut jumpStep(FallFade &f, uint32_t st, uint32_t sub, float rise, int fallBlend, bool landOnTouch, bool still)
{
    JumpOut o;
    if (f.state != st)
        f = FallFade{st, 0u, 0u, 0.f};
    const uint32_t was = f.sub;
    f.sub = sub;
    if ((sub == 6 || sub == 8) && fallBlend >= 0)
    {
        if (was != 6 && was != 8)
        {
            f.n = 0;
            f.w0 = rise;
            o.fallStarted = true;
        }
        ++f.n;
        const float k = fallBlend > 0 ? 1.f - float(f.n) / float(fallBlend) : 0.f;
        const float target = f.w0 * (k > 0.f ? k : 0.f);
        if (target < rise)
            o.setRise = true, o.rise = target;
    }
    if (landOnTouch && sub == 8)
        o.setLand = true, o.land = 0.f;
    else if (landOnTouch && sub == 9 && was == 8 && still)
        o.setLand = true, o.land = 1.f, o.landed = true;
    if (sub != 6 && sub != 8 && sub != 9)
        f.state = 0;
    return o;
}

// Every slot's rows (a rollback piece: wotm_rollback.inc)
struct Moves
{
    TurnRow turn[wotm::bigfight::kMaxSlots];
    FallFade fall[wotm::bigfight::kMaxSlots];
};
} // namespace wotm::custommoves
