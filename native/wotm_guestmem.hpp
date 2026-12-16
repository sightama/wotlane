// ABOUTME: Host code writing guest RAM: the bytes go in and their 4 KB pages are marked written, so the rollback snapshot (which copies
// ABOUTME: only the pages written since a save) sees them. Every write into guest RAM from native/ goes through these (tools/guest_write_lint.py).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Inside the runtime the marks go to its written-page flags (g_ps2WrittenPages); the unit tests build these headers without it
#if __has_include("runtime/ps2_memory.h")
#include "runtime/ps2_memory.h"
#define WOTM_GUESTMEM_MARKS 1
#endif

namespace wotm::guestmem
{
// Guest pointers folded into the runtime's RAM (PS2_RAM_MASK: 64 MB, or 128 in a server-only build of the server's copy); the unit
// tests use 64
#ifdef WOTM_GUESTMEM_MARKS
inline constexpr uint32_t kRamMask = PS2_RAM_MASK;
#else
inline constexpr uint32_t kRamMask = 0x3FFFFFFu;
#endif
// The top of the 64 MB layout. The map creator's reserve and the top-of-RAM slots the port's hooks write sit under it in every build,
// so a build with 128 MB keeps every address of a 64 MB one (a pointer to a slot is the same in both games' RAM) and only adds room
// above it
inline constexpr uint32_t kLayoutTop = 0x4000000u;
// Slots in the top-of-RAM page (kLayoutTop - 0x1000 up to kLayoutTop) that other headers check against: split4's 4 quadrant ViewDefs
// (0xC0 each), the Mecha's block (wotm_mecha.hpp) and modes4's font text (8 x 0x80); the small ones above sit next to their users
inline constexpr uint32_t kQuadViewDefs = kLayoutTop - 0x1000u, kQuadViewDefsEnd = kQuadViewDefs + 4u * 0xC0u;
inline constexpr uint32_t kFontText = kLayoutTop - 0x800u, kFontTextEnd = kFontText + 8u * 0x80u;

inline void markWritten(uint32_t addr, size_t bytes)
{
#ifdef WOTM_GUESTMEM_MARKS
    ps2MarkWritten(addr, bytes);
#else
    (void)addr;
    (void)bytes;
#endif
}

inline void copy(uint8_t *ram, uint32_t addr, const void *src, size_t bytes)
{
    std::memcpy(ram + addr, src, bytes);
    markWritten(addr, bytes);
}

inline void move(uint8_t *ram, uint32_t to, uint32_t from, size_t bytes)
{
    std::memmove(ram + to, ram + from, bytes);
    markWritten(to, bytes);
}

inline void fill(uint8_t *ram, uint32_t addr, uint8_t value, size_t bytes)
{
    std::memset(ram + addr, value, bytes);
    markWritten(addr, bytes);
}

template <typename T>
inline void put(uint8_t *ram, uint32_t addr, T value)
{
    std::memcpy(ram + addr, &value, sizeof value);
    markWritten(addr, sizeof value);
}
}
