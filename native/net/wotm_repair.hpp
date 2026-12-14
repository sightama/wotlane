// ABOUTME: Client-side mid-fight repair state machine and compressed first-frame storage (tier 1 step 7, design section 9):
// ABOUTME: watches Repair messages and snapshot arrival, packs/unpacks the first frame with zstd, and parses WOTM_DESYNC_AT lists.
#pragma once

#include "../wotm_rollback.hpp"
#include "wotm_net_client.hpp"
#include "wotm_promote.hpp"

#include <zstd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace wotm_net
{
    // Watches MatchClient::repairAt() and snapshot arrival on a repair-capable member (WOTM_REPAIR=1).
    // Only fires Ready once per repairAt() value, and uses StateWaitWatch to detect stalled transfers.
    class RepairWatch
    {
    public:
        enum class Event
        {
            None,
            Wait,       // a new Repair arrived and its snapshot is still in flight
            Ready,      // the copy's snapshot for this repair is whole and ready to decode and restore
            TimedOut,   // the snapshot stalled or did not arrive within StateWaitWatch limits
        };

        bool waiting() const { return waiting_; }
        uint32_t lastRepairAt() const { return lastRepairAt_; }

        void cancel() { waiting_ = false; }

        Event poll(uint32_t repairAt, bool snapshotReady, double nowMs, uint64_t recvBytes)
        {
            if (repairAt != MatchClient::kNoFrame && repairAt != lastRepairAt_)
            {
                lastRepairAt_ = repairAt;
                if (snapshotReady)
                {
                    waiting_ = false;
                    return Event::Ready;
                }
                waiting_ = true;
                waitWatch_.reset(nowMs, recvBytes);
                return Event::Wait;
            }
            if (!waiting_)
                return Event::None;
            if (snapshotReady)
            {
                waiting_ = false;
                return Event::Ready;
            }
            if (waitWatch_.timedOut(nowMs, recvBytes))
            {
                waiting_ = false;
                return Event::TimedOut;
            }
            return Event::None;
        }

    private:
        uint32_t lastRepairAt_ = MatchClient::kNoFrame;
        bool waiting_ = false;
        StateWaitWatch waitWatch_;
    };

    // Keeps a member's first-frame rollback snapshot compressed with zstd (level 1) so a mid-fight repair can decode the copy's
    // drop-in delta without holding ~49 MB of uncompressed RAM for the entire fight. Sound stream blobs are shared_ptr references
    // already held by Baseline, so they cost zero extra bytes.
    struct CompressedSnapshot
    {
        static constexpr int kLevel = 1;

        uint32_t frame = 0;
        std::vector<size_t> ends;
        wotm::rollback::Ranges pagedRanges;
        std::vector<wotm::rollback::Blob> blobs;
        size_t bytesSize = 0;
        size_t pagedSize = 0;
        std::vector<uint8_t> zBytes;
        std::vector<uint8_t> zPaged;
        bool valid = false;

        bool empty() const { return !valid; }
        size_t rawBytes() const { return bytesSize + pagedSize; }
        size_t compressedBytes() const { return zBytes.size() + zPaged.size(); }

        void clear()
        {
            *this = CompressedSnapshot{};
        }

        bool pack(const wotm::rollback::Snapshot &src)
        {
            clear();
            auto compressBuf = [](const std::vector<uint8_t> &in, std::vector<uint8_t> &out) -> bool {
                out.clear();
                if (in.empty())
                    return true;
                const size_t bound = ZSTD_compressBound(in.size());
                if (ZSTD_isError(bound))
                    return false;
                out.resize(bound);
                const size_t n = ZSTD_compress(out.data(), out.size(), in.data(), in.size(), kLevel);
                if (ZSTD_isError(n))
                {
                    out.clear();
                    return false;
                }
                out.resize(n);
                out.shrink_to_fit();
                return true;
            };
            if (!compressBuf(src.bytes, zBytes) || !compressBuf(src.paged, zPaged))
            {
                clear();
                return false;
            }
            frame = src.frame;
            ends = src.ends;
            pagedRanges = src.pagedRanges;
            blobs = src.blobs;
            bytesSize = src.bytes.size();
            pagedSize = src.paged.size();
            valid = true;
            return true;
        }

        bool unpack(wotm::rollback::Snapshot &dst) const
        {
            if (!valid)
                return false;
            auto decompressBuf = [](const std::vector<uint8_t> &in, size_t expected, std::vector<uint8_t> &out) -> bool {
                out.clear();
                if (expected == 0u)
                    return in.empty();
                out.resize(expected);
                const size_t n = ZSTD_decompress(out.data(), out.size(), in.data(), in.size());
                if (ZSTD_isError(n) || n != expected)
                {
                    out.clear();
                    return false;
                }
                return true;
            };
            wotm::rollback::Snapshot out;
            if (!decompressBuf(zBytes, bytesSize, out.bytes) || !decompressBuf(zPaged, pagedSize, out.paged))
                return false;
            out.frame = frame;
            out.ends = ends;
            out.pagedRanges = pagedRanges;
            out.blobs = blobs;
            dst = std::move(out);
            return true;
        }
    };

    // Parses WOTM_DESYNC_AT ("180" or "180,450") into a sorted, deduplicated list of frame numbers.
    inline std::vector<uint32_t> parseDesyncFrames(const char *env)
    {
        std::vector<uint32_t> out;
        if (!env || !*env)
            return out;
        const char *p = env;
        while (*p)
        {
            while (*p && (*p == ',' || std::isspace(static_cast<unsigned char>(*p))))
                ++p;
            if (!*p)
                break;
            char *end = nullptr;
            const unsigned long v = std::strtoul(p, &end, 10);
            if (end > p && (*end == '\0' || *end == ',' || std::isspace(static_cast<unsigned char>(*end))))
                out.push_back(static_cast<uint32_t>(v));
            while (*p && *p != ',')
                ++p;
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
}
