// ABOUTME: A world fight's seats 5 to 8 changing hands between the game's AI and a player at a frame, with no game in it: the seat follows
// ABOUTME: the bot mark of its input (wotm_lockstep.hpp), and the AI-only damage factor goes with it. Used by wotm_multi.inc.
#pragma once

#include <cstdint>

namespace wotm::seats
{
constexpr uint32_t kOne = 0x3F800000u;   // 1.0f: a player's damage factor (the AI's is its own, set by Monster::aiInit)

// One seat's host state (a rollback snapshot piece): who drives it now, and the AI's damage factor from when a player took it over
struct Seat
{
    uint8_t ai = 0;            // the game's AI drives it (its input carried the bot mark)
    uint8_t haveAiDamage = 0;  // aiDamage holds the AI's factor (a seat a player held from the start never had one)
    uint16_t unused = 0;
    uint32_t aiDamage = 0;     // the float's bits
    static Seat bot() { return {1, 0, 0, 0}; }
    static Seat player() { return {0, 0, 0, 0}; }
};

struct Change
{
    bool ai = false;      // the AI drives the seat on this frame (else the pad)
    bool write = false;   // the seat changed hands: its Ai damage factor becomes `damage`
    uint32_t damage = 0;
};

// At the seat's input update for a frame: `botInput` is whether its input for the frame carries the bot mark, `damage` the Ai damage
// factor's bits now. Taken over, the factor becomes 1 and the AI's is kept; handed back, the AI's comes back (a seat with none keeps
// the factor it has: Monster::aiInit sets the AI's at its next spawn)
inline Change update(Seat &s, bool botInput, uint32_t damage)
{
    if (botInput == (s.ai != 0))
        return {botInput, false, 0};
    s.ai = botInput ? 1 : 0;
    if (!botInput)
    {
        s.aiDamage = damage;
        s.haveAiDamage = 1;
        return {false, true, kOne};
    }
    return {true, s.haveAiDamage != 0, s.aiDamage};
}
}   // namespace wotm::seats
