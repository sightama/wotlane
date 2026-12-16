// ABOUTME: A world fight's pad seats changing hands between the game's AI and a player at a frame, with no game in it (the seat follows the
// ABOUTME: bot mark of its input, and the AI-only damage factor goes with it), and which game slot each seat is. Used by wotm_multi.inc.
#pragma once

#include <cstdint>
#include <cstdlib>

namespace wotm::seats
{
// The game's slot of net seat `seat` (TheGame::m_monsters index, and the drawing's view: 0 to 3 a game player's view, 4 + k pad AI k's
// chase camera) in a fight whose game has `players` players (1 to 4): their seats come first, and the pad seats after them are the
// game's AIs, which TheGame keeps from slot 4 on. With 4 players every seat is its own slot
inline int slotOfSeat(int seat, int players) { return seat < players ? seat : 4 + seat - players; }
// The seat of game slot `slot`, -1 for a player slot the game does not have
inline int seatOfSlot(int slot, int players)
{
    if (slot < 0)
        return -1;
    if (slot < 4)
        return slot < players ? slot : -1;
    return players + slot - 4;
}
// The game's players from WOTM_NETPARK (a parked world fight: its starters, 1 to 4, docs/ONLINE.md "The global world"); anything else 4
inline int gamePlayers(const char *park)
{
    const int n = park ? std::atoi(park) : 0;
    return n >= 1 && n <= 4 ? n : 4;
}
// This process's game players (its WOTM_NETPARK, read once): every PC of a fight and its copy get the same from the MATCH line
inline int envGamePlayers()
{
    static const int n = gamePlayers(std::getenv("WOTM_NETPARK"));
    return n;
}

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
