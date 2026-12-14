// ABOUTME: Custom stages (MODS.md, "Custom stages"; registry in native/wotm_mods.hpp): maps slots 18..23 to their base stage on
// ABOUTME: confirm by writing the custom id into GameLevelNames[base] and restoring the retail table on return to the menus.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "wotm_guestmem.hpp"
#include "wotm_mods.hpp"
#include "wotm_syms.h"

namespace wotm_stages
{
constexpr uint32_t kNames = wotm::sym::GameLevelNames_006EF748;   // char[28][10]
constexpr uint32_t kLevelNum = wotm::sym::shellInfo + 0x2BB0;     // Shell::m_levelNum

inline char g_orig[28][10] = {};
inline bool g_saved[28] = {};
inline const wotm::mods::CustomStage *g_active = nullptr;   // active custom stage of the session (nullptr = stock stage)

inline uint32_t levelNum(const uint8_t *rdram)
{
    uint32_t v = 0;
    std::memcpy(&v, rdram + (kLevelNum & 0x1FFFFFFu), 4);
    return v;
}

// Restores any GameLevelNames entries overwritten by a custom stage
inline void restore(uint8_t *rdram)
{
    for (int i = 0; i < 28; ++i)
    {
        const uint32_t off = (kNames + 10u * uint32_t(i)) & 0x1FFFFFFu;
        if (g_saved[i] && std::memcmp(rdram + off, g_orig[i], 10) != 0)
            wotm::guestmem::copy(rdram, off, g_orig[i], 10);
    }
    g_active = nullptr;
}

// Activates custom stage `st`: sets m_levelNum to base and GameLevelNames[base] to st->id. Returns st (or nullptr).
inline const wotm::mods::CustomStage *activate(uint8_t *rdram, const wotm::mods::CustomStage *st)
{
    if (!st || !st->base)
        return nullptr;
    const int base = st->base->level;
    if (base < 0 || base >= 28)
        return nullptr;
    const uint32_t off = (kNames + 10u * uint32_t(base)) & 0x1FFFFFFu;
    if (!g_saved[base])
    {
        std::memcpy(g_orig[base], rdram + off, 10);
        g_saved[base] = true;
    }
    char name[10] = {};
    std::memcpy(name, st->id.c_str(), std::min<size_t>(st->id.size(), 9));
    wotm::guestmem::copy(rdram, off, name, 10);
    const uint32_t b = uint32_t(base);
    wotm::guestmem::copy(rdram, kLevelNum & 0x1FFFFFFu, &b, 4);
    g_active = st;
    std::fprintf(stderr, "[stages] custom %s (\"%s\", %s): slot %d -> base %s (%d)\n", st->id.c_str(), st->name.c_str(), st->mod.c_str(),
                 st->slot, st->base->name, base);
    return st;
}

// Looks up m_levelNum in the registry's custom stages (slots 18..23) and activates it when present
inline const wotm::mods::CustomStage *activate(uint8_t *rdram)
{
    const uint32_t lvl = levelNum(rdram);
    return lvl < 28 ? activate(rdram, wotm::mods::Registry::get().customStageBySlot(int(lvl))) : nullptr;
}
} // namespace wotm_stages
