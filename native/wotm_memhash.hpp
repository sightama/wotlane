// ABOUTME: Hashes of guest memory for the desync check: 128 KB blocks of the lower 32 MB, and blocks of the RAM above it hashed only
// ABOUTME: where the game uses it (the ranges the rollback snapshot keeps), from the live RAM or from a kept state's paged bytes.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace wotm::memhash
{
    constexpr uint32_t kLower = 32u * 1024u * 1024u;   // the guest's own 32 MB
    constexpr uint32_t kBlockSize = 128u * 1024u;
    constexpr uint32_t kLowerBlocks = kLower / kBlockSize, kUpperBlocks = kLower / kBlockSize;   // 256 each
    using Ranges = std::vector<std::pair<uint32_t, uint32_t>>;   // [from, to) guest addresses, in order, page aligned

    // FNV-1a over 64-bit words (n a multiple of 8)
    inline uint64_t bytes(const uint8_t *p, size_t n)
    {
        uint64_t h = 0xcbf29ce484222325ull;
        const uint64_t *w = reinterpret_cast<const uint64_t *>(p);
        for (size_t i = 0; i < n / 8u; ++i)
        {
            h ^= w[i];
            h *= 0x100000001b3ull;
        }
        return h;
    }

    // Guest memory as a hash reads it: the live RAM (`data` addressed by guest address) or a kept state's paged bytes (`compact`: the
    // ranges' bytes one after the other, the lower 32 MB first). `ranges` are the ranges in use, the lower 32 MB included
    struct Ram
    {
        const uint8_t *data = nullptr;
        const Ranges *ranges = nullptr;
        bool compact = false;
    };

    // FNV fold of the hashes of the parts of [from, to) present in ram.ranges, in address order; 0 when none of [from, to) is in use
    // (or when ram has no ranges). Produces the same hash whether ram is live memory or a kept state's compact paged bytes.
    inline uint64_t rangeHash(const Ram &ram, uint32_t from, uint32_t to)
    {
        if (!ram.ranges || from >= to)
            return 0u;
        uint64_t h = 0;
        bool any = false;
        size_t at = 0;   // offset of the range in compact bytes
        for (const auto &[a, b] : *ram.ranges)
        {
            const uint32_t lo = std::max(a, from), hi = std::min(b, to);
            if (lo < hi)
            {
                const uint8_t *p = ram.compact ? ram.data + at + (lo - a) : ram.data + lo;
                h = ((any ? h : 0xcbf29ce484222325ull) ^ bytes(p, hi - lo)) * 0x100000001b3ull;
                any = true;
            }
            at += b - a;
        }
        return any ? h : 0u;
    }

    // Folds [from, to) into a total state hash only when that range is in use; returns `total` unchanged otherwise.
    inline uint64_t foldRange(uint64_t total, const Ram &ram, uint32_t from, uint32_t to)
    {
        if (const uint64_t extra = rangeHash(ram, from, to))
            return (total ^ extra) * 0x100000001b3ull;
        return total;
    }

    // Upper block j (guest 0x2000000 + j * 128 KB): the FNV fold of the hashes of its parts in use, in address order; 0 when none of it is
    // in use (the RAM there holds nothing of the game's: leftovers of an earlier load must not count)
    inline uint64_t upperBlock(const Ram &ram, uint32_t j)
    {
        const uint32_t from = kLower + j * kBlockSize;
        return rangeHash(ram, from, from + kBlockSize);
    }
}
