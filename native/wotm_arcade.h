// Arcade mode (NATIVE.md, "Runtime: arcade mode"): state shared between the menu (wotm_mainmenu.inc and wotm_padsel.inc, which arm and
// disarm it) and the fight hooks (native/runtime/wotm_arcade.inc, included by wotm_overrides.cpp). Plan and the owner's decisions in
// upstream 35f620e9:docs/investigacoes/2026-11-13/modo_arcade_plano.md.
#pragma once
#include <atomic>
#include <cstdio>

namespace wotm_arcade
{
// Armed by the ARCADE row of screens 2 and 5 (wotm_mainmenu.inc): the flow skips the stage selection (wotm_padsel.inc,
// changeScreenHook); the first session after that rolls the 5 fights and turns g_on on (wotm_arcade.inc). The main menu disarms and
// turns it off.
inline std::atomic<bool> g_armed{false};
inline std::atomic<bool> g_on{false};
inline void menuDisarm(const char *where)
{
    const bool a = g_armed.exchange(false), o = g_on.exchange(false);
    if (a || o)
        std::fprintf(stderr, "[arcade] disarmed (%s)\n", where);
}
}
