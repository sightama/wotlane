// ABOUTME: The room in the retail shadow packets (psObjDma: one 16 KB packet per shadow blocker) that psObjectCull appends each object to:
// ABOUTME: what one object costs, and which active blockers can still take it without writing past their packet.
#pragma once

#include <cstdint>

namespace wotm::shadowpkt
{
    // psObjDma (0x51C800) holds one packet of 0x4000 bytes per blocker of psBlkLst; psObjIdx[k] counts the qwords blocker k's packet
    // holds. The game has no check: a stage dense enough with shadow receivers (the full Maua patch, CHAO's thousands of strips) runs a
    // packet past its 16 KB, through the next blockers' and on over the data behind psObjDma (psFilterDma, gRand, MemoryStack::global, ...)
    constexpr uint32_t kBlockers = 10u;
    constexpr uint32_t kBlockerQwords = 0x4000u / 16u;

    // qwords psObjectCull adds to psObjIdx[k] for one object: 10, plus 1 and 3 per strip when the object's strip count (u16 at +0x5A)
    // is not 0. It writes one qword past them (the next object's first one overwrites it)
    constexpr uint32_t objectQwords(uint32_t strips)
    {
        return strips ? 11u + 3u * strips : 10u;
    }

    // `mask` (the active blockers, bit k for blocker k) with every blocker whose packet cannot take one more object of `strips` strips
    // cleared: the last qword the object writes, idx[k] + objectQwords(strips), must stay inside the blocker's packet. Bits past the
    // game's blockers are left as they are
    inline uint32_t roomMask(uint32_t mask, const uint32_t (&idx)[kBlockers], uint32_t strips)
    {
        const uint64_t cost = objectQwords(strips);
        for (uint32_t k = 0; k < kBlockers; ++k)
            if ((mask >> k & 1u) && uint64_t(idx[k]) + cost >= kBlockerQwords)
                mask &= ~(1u << k);
        return mask;
    }
}
