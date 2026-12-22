// ABOUTME: Read-only view of the match's score for the page's result card: each fighter's monster type and rounds won, the wins needed
// ABOUTME: and rounds played, read from guest RAM and published for the page (wotm_web_result). Never writes game state.
#pragma once

#include <atomic>
#include <cstdint>

#include "wotm_seats.hpp"
#include "wotm_syms.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace wotm::matchresult
{
constexpr int kMaxFighters = 8;   // the score's (the result card's) fighters
constexpr int kMaxSeats = 30;     // monster slots whose kills and deaths are published: every seat of a world, past 16 on a big map
// the score's own cells (5 + 2 per fighter), then kills and deaths per monster slot (see publishKillsAndDeaths)
constexpr int kKdTracked = 5 + 2 * kMaxFighters, kKdDeaths = kKdTracked + 1, kKdKills = kKdDeaths + kMaxSeats;
constexpr int kCells = kKdKills + kMaxSeats;   // see cell()

// TheGame (shellGame) and Shell (shellInfo) fields, as declared in include/game/game.h and shell.h
constexpr uint32_t kGame = wotm::sym::shellGame, kShell = wotm::sym::shellInfo;
constexpr uint32_t kMonsters = kGame + 0x120380;   // Monster *[]: one pointer per slot, players first, then the AIs
constexpr uint32_t kNumMonsters = kGame + 0x1203D8;
constexpr uint32_t kTypeBits = 0x14, kWinsThisGame = 0x3C;   // Monster: type in bits 5 and up, rounds won this match
constexpr uint32_t kKillTarget = kShell + 0x2A44, kRoundsPlayed = kShell + 0x2B5C, kInSession = kShell + 0x2BCC;

struct Fighter
{
    int type = 0;   // the monster's type (1 Congar ... 11 Zorgulon, the lobby's monster ids), 0 when there is none
    int wins = 0;   // rounds won this match
};

struct Result
{
    bool session = false;   // a play session is running; false in menus (nothing else is meaningful then)
    int count = 0;          // fighters
    int target = 0;         // wins needed to take the match, 0 for endless
    int rounds = 0;         // rounds played
    Fighter fighter[kMaxFighters];

    int totalWins() const
    {
        int n = 0;
        for (int i = 0; i < count; ++i) n += fighter[i].wins;
        return n;
    }

    // the fighter that has the wins target, -1 for none (also an endless match), -2 for a tie at the target
    int winner() const
    {
        if (target <= 0) return -1;
        int best = -1, top = 0, atTop = 0;
        for (int i = 0; i < count; ++i)
        {
            if (fighter[i].wins < target) continue;
            if (fighter[i].wins > top) { top = fighter[i].wins; best = i; atTop = 1; }
            else if (fighter[i].wins == top) ++atTop;
        }
        return atTop > 1 ? -2 : best;
    }
};

// `R` is wotm::Ram (u32, ok). Pointers are KSEG-masked like the game's own code does; the list ends at the first slot whose pointer is
// not in RAM. Fighter i is seat i: its slot in a game of `players` players (wotm::seats::slotOfSeat; the AIs from slot 4)
template <class R> Result read(const R &ram, int players = 4)
{
    Result r;
    r.session = ram.u32(kInSession) != 0;
    if (!r.session) return r;
    const uint32_t n = ram.u32(kNumMonsters);
    r.target = int(ram.u32(kKillTarget));
    r.rounds = int(ram.u32(kRoundsPlayed));
    for (uint32_t i = 0; i < n && i < uint32_t(kMaxFighters); ++i)
    {
        const uint32_t m = ram.u32(kMonsters + 4 * uint32_t(seats::slotOfSeat(int(i), players))) & 0x1FFFFFFFu;
        if (!m || !ram.ok(m + kWinsThisGame)) break;
        r.fighter[r.count].type = int(ram.u32(m + kTypeBits) >> 5);
        r.fighter[r.count].wins = int(ram.u32(m + kWinsThisGame));
        ++r.count;
    }
    return r;
}

// The cells the page reads (wotm_web_result): 0 session (0 or 1), 1 fighters, 2 wins target, 3 rounds played, 4 winner (see
// Result::winner), then per fighter its type and wins (5 + 2 * i, 6 + 2 * i)
inline std::atomic<int32_t> &cell(int i)
{
    static std::atomic<int32_t> cells[kCells];
    return cells[i];
}

inline void publish(const Result &r)
{
    cell(0) = r.session ? 1 : 0;
    cell(1) = r.count;
    cell(2) = r.target;
    cell(3) = r.rounds;
    cell(4) = r.winner();
    for (int i = 0; i < kMaxFighters; ++i)
    {
        cell(5 + 2 * i) = i < r.count ? r.fighter[i].type : 0;
        cell(6 + 2 * i) = i < r.count ? r.fighter[i].wins : 0;
    }
}

// Kills and deaths of the first kMaxSeats monster slots (`n` slots in the arrays; the global world's fight book): cell kKdTracked is the
// number of slots the fight counts (1 to kMaxSeats; more than the score's fighters when players 5 to 30 are pad-driven AIs), the deaths
// follow from kKdDeaths and the kills from kKdKills. Not counting: 0 everywhere. Written by the game's thread when a death is counted (not
// by the drawing: the numbers are the fight's, the same on every PC).
inline void publishKillsAndDeaths(bool tracked, const int *kills, const int *deaths, int n)
{
    if (n > kMaxSeats)
        n = kMaxSeats;
    tracked = tracked && n > 0;   // no slot known: nothing to count
    if (!tracked)
        cell(kKdTracked) = 0;
    for (int i = 0; i < kMaxSeats; ++i)
    {
        cell(kKdDeaths + i) = tracked && i < n ? deaths[i] : 0;
        cell(kKdKills + i) = tracked && i < n ? kills[i] : 0;
    }
    if (tracked)
        cell(kKdTracked) = n;   // last: a read that sees the fight tracked sees its numbers

}
}

#ifdef __EMSCRIPTEN__
// called by the page (web/boot.js): one cell of the last published score, 0 for an index outside them
extern "C" EMSCRIPTEN_KEEPALIVE inline double wotm_web_result(int which)
{
    return which >= 0 && which < wotm::matchresult::kCells ? wotm::matchresult::cell(which).load() : 0;
}
#endif
