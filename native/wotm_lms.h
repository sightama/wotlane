// Last Monster Standing mode (NATIVE.md, "Runtime: last monster standing"): state shared between the menu (wotm_mainmenu.inc,
// which arms, and wotm_padsel.inc, which disarms at the main menu), the co-op (the screen with whoever remains) and the fight hooks
// (native/runtime/wotm_lms.inc, included by wotm_overrides.cpp).
#pragma once
#include <atomic>
#include <cstdio>

#include "wotm_fightbook.hpp"

namespace wotm_lms
{
// Armed by the LAST MONSTER STANDING row of screens 2 and 5 (wotm_mainmenu.inc): the flow is the free-for-all's; the fight's
// InitPlayerLives turns g_on on (wotm_lms.inc). The main menu disarms and turns it off.
inline std::atomic<bool> g_armed{false};
inline std::atomic<bool> g_on{false};
inline bool on() { return g_on.load(std::memory_order_relaxed); }
inline void menuDisarm(const char *where)
{
    const bool a = g_armed.exchange(false), o = g_on.exchange(false);
    if (a || o)
        std::fprintf(stderr, "[lms] disarmed (%s)\n", where);
}

// Per-monster bookkeeping of the running fight, by monster slot (players 0..3, the AIs after them; all 16 slots are tracked): respawns left,
// kills and deaths.
// Reset at every InitPlayerLives while the mode is on (also on PLAY AGAIN); read it from anywhere (the main thread and the EE thread
// should read it between frames). Other modes can reuse the same Book: reset() it for their fight, spendRespawn() when a monster is
// brought back, recordDeath() when one goes down.
inline wotm::fightbook::Book g_book;
}
