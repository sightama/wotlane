// ABOUTME: A world fight's pad seats changing hands between the game's AI and a player at a frame, with no game in it (the seat follows the
// ABOUTME: bot mark of its input, and the AI-only damage factor goes with it), and which game slot each seat is. Used by wotm_multi.inc.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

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
// The AIs the game holds for a fight of `seats` seats: 12 (TheGame::m_monsters[4..15]), and past 16 seats the past-16 tables' 26
// (m_monsters[4..29], wotm_bigfight.hpp: a big-map world fight seats them, every game of it on those tables)
inline int gameAiSeats(int seats) { return seats > 16 ? 26 : 12; }
// The most seats (WOTM_PLAYERS) a game can play: 16, or 30 on the past-16 tables (WOTM_PAST16=1, 128 MB), the only ones past 12 AIs
inline int maxSeats(bool past16) { return past16 ? 30 : 16; }
// The game's players in a fight of `seats` seats that asks for `wanted`: no more than the seats, and at least the seats past the AIs
// the game holds (gameAiSeats), so no seat lands past its pad seats whatever WOTM_NETPARK says
inline int fightGamePlayers(int seats, int wanted) { return std::max(std::min(seats, wanted), seats - gameAiSeats(seats)); }
// The game players from WOTM_PLAYERS (`players`) and WOTM_NETPARK (`park`): seats past maxSeats(past16) are ignored, as the runtime
// ignores them (wotm_overrides.cpp), so every reader of the seats computes the game's own slots
inline int gamePlayersOf(const char *players, const char *park, bool past16)
{
    const int seats = players ? std::atoi(players) : 0;
    const int wanted = gamePlayers(park);
    return seats >= 1 && seats <= maxSeats(past16) ? fightGamePlayers(seats, wanted) : wanted;
}
// This process's game players (its WOTM_NETPARK, WOTM_PLAYERS and WOTM_PAST16, read once): every PC of a fight and its copy get the
// same from the MATCH line
inline int envGamePlayers()
{
    static const int n = [] {
        const char *past16 = std::getenv("WOTM_PAST16");
        return gamePlayersOf(std::getenv("WOTM_PLAYERS"), std::getenv("WOTM_NETPARK"), past16 && std::strcmp(past16, "1") == 0);
    }();
    return n;
}

// The seat a spectator follows (from 0; -1 every view) among `seats`, where bit n of `parked` is seat n parked: `seat` itself when it
// is not parked, else the first seat that is not (-1 when every one is)
inline int followableSeat(int seat, uint32_t parked, int seats)
{
    if (seat < 0 || (seat < seats && !((parked >> seat) & 1u)))
        return seat;
    for (int s = 0; s < seats; ++s)
        if (!((parked >> s) & 1u))
            return s;
    return -1;
}
// The next seat after `seat` that is not parked, wrapping (Tab), -1 when every one is
inline int nextFollowableSeat(int seat, uint32_t parked, int seats)
{
    for (int step = 1; step <= seats; ++step)
        if (const int s = (seat + step + seats) % seats; !((parked >> s) & 1u))
            return s;
    return -1;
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
