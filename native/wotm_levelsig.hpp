// ABOUTME: A signature of a stage load as a thin client draws against it: the loaded file table and the level patch's arena, right after
// ABOUTME: the patch. The server's copy sends its own with each streamed frame; a thin client whose differs draws nothing (wotm_thin.inc).
#pragma once

#include "wotm_fileview.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace wotm::levelsig
{
// guest RAM as FileView reads it: `size` bytes (a power of two), addresses folded into it
struct Raw
{
    const uint8_t *p;
    uint32_t mask;
    uint8_t u8(uint32_t a) const { return p[a & mask]; }
    uint16_t u16(uint32_t a) const { uint16_t v; std::memcpy(&v, p + (a & mask), 2); return v; }
    uint32_t u32(uint32_t a) const { uint32_t v; std::memcpy(&v, p + (a & mask), 4); return v; }
};

inline uint64_t mix(uint64_t h, const void *data, size_t n)
{
    const uint8_t *b = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < n; ++i)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}
template <class T> uint64_t mix(uint64_t h, T v) { return mix(h, &v, sizeof v); }

// FNV-1a over each file kind's count and addresses (the first count + 1: the last one's end), then the arena's range and its bytes
// [arena, arenaTop) (cut at the end of `ram`). Taken right after the level patch (wotm_levelpatch.inc applyFor), before the game writes
// any of it, so the copy and every client that loaded the same files and patch get the same one
inline uint64_t of(const uint8_t *ram, uint32_t ramSize, uint32_t arena, uint32_t arenaTop)
{
    const Raw r{ram, ramSize - 1u};
    const FileView<Raw> fv(r);
    uint64_t h = 0xCBF29CE484222325ull;
    for (int kind = 0; kind < 3; ++kind)
    {
        const int n = std::clamp(fv.count(kind), 0, fv.slots());
        h = mix(h, n);
        for (int i = 0; i <= n; ++i)
            h = mix(h, fv.addr(kind, i));
    }
    const uint32_t end = std::min(arenaTop, ramSize);
    h = mix(h, arena), h = mix(h, end);
    if (arena < end)
        h = mix(h, ram + arena, end - arena);
    return h;
}
}
