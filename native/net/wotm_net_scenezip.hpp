// ABOUTME: A thin spectator's frames of drawing compressed with zstd against the frame it got before (docs/ONLINE.md "Thin spectators"):
// ABOUTME: the server packs per spectator, the spectator unpacks; the first frame and one every kKeyEvery go alone.
#pragma once

#include "wotm_net_proto.hpp"

#include <zstd.h>

#include <cstdint>
#include <vector>

namespace wotm_net::scenezip
{
    // A packed frame: 1 byte (0: alone; 1: against the frame before), that frame's number, the size it opens to, then the zstd frame.
    // The frame before is the prefix (zstd's raw-content dictionary): most of a frame is what the one before had, in another order
    constexpr size_t kHeader = 9;
    constexpr int kLevel = 3;
    constexpr int kKeyEvery = 300;   // a frame alone this often: a reader that lost its base gets one back within 10 s at 30 Hz

    inline void put32(std::vector<uint8_t> &b, size_t at, uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            b[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
    }
    inline uint32_t get32(const std::vector<uint8_t> &b, size_t at)
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i)
            v |= static_cast<uint32_t>(b[at + static_cast<size_t>(i)]) << (8 * i);
        return v;
    }

    // One per spectator, on the server: it packs each frame against the one it packed before, which that spectator has (frames go to
    // it whole and in order, Server::sendScenes)
    class Packer
    {
    public:
        Packer() : c_(ZSTD_createCCtx()) {}
        ~Packer() { ZSTD_freeCCtx(c_); }
        Packer(const Packer &) = delete;
        Packer &operator=(const Packer &) = delete;

        bool pack(uint32_t frame, const std::vector<uint8_t> &raw, std::vector<uint8_t> &out)
        {
            if (!c_ || raw.size() > proto::kMaxScene)
                return false;
            const bool alone = base_.empty() || sinceKey_ >= kKeyEvery;
            ZSTD_CCtx_reset(c_, ZSTD_reset_session_only);
            ZSTD_CCtx_setParameter(c_, ZSTD_c_compressionLevel, kLevel);
            if (!alone)
                ZSTD_CCtx_refPrefix(c_, base_.data(), base_.size());   // for this frame only
            out.resize(kHeader + ZSTD_compressBound(raw.size()));
            const size_t n = ZSTD_compress2(c_, out.data() + kHeader, out.size() - kHeader, raw.data(), raw.size());
            if (ZSTD_isError(n))
                return false;
            out.resize(kHeader + n);
            if (out.size() > proto::kMaxScene)   // more than a reader takes (a frame that does not compress): not sent, the base stays
                return false;
            out[0] = alone ? 0 : 1;
            put32(out, 1, baseFrame_);
            put32(out, 5, static_cast<uint32_t>(raw.size()));
            base_ = raw, baseFrame_ = frame;
            sinceKey_ = alone ? 1 : sinceKey_ + 1;
            return true;
        }

    private:
        ZSTD_CCtx *c_;
        std::vector<uint8_t> base_;
        uint32_t baseFrame_ = 0;
        int sinceKey_ = 0;
    };

    // The spectator's side: false (and its base unchanged) for bytes that are no packed frame, or a frame packed against one it does
    // not have
    class Unpacker
    {
    public:
        Unpacker() : d_(ZSTD_createDCtx()) {}
        ~Unpacker() { ZSTD_freeDCtx(d_); }
        Unpacker(const Unpacker &) = delete;
        Unpacker &operator=(const Unpacker &) = delete;

        bool unpack(uint32_t frame, const std::vector<uint8_t> &msg, std::vector<uint8_t> &raw)
        {
            if (!d_ || msg.size() < kHeader)
                return false;
            const uint8_t kind = msg[0];
            const uint32_t base = get32(msg, 1), size = get32(msg, 5);
            if (kind > 1 || size > proto::kMaxScene || (kind == 1 && (!haveBase_ || base != baseFrame_)))
                return false;
            ZSTD_DCtx_reset(d_, ZSTD_reset_session_only);
            if (kind == 1)
                ZSTD_DCtx_refPrefix(d_, base_.data(), base_.size());
            std::vector<uint8_t> out(size);
            const size_t n = ZSTD_decompressDCtx(d_, out.data(), out.size(), msg.data() + kHeader, msg.size() - kHeader);
            if (ZSTD_isError(n) || n != size)
                return false;
            raw = out;
            base_ = std::move(out), baseFrame_ = frame, haveBase_ = true;
            return true;
        }
        void reset() { base_.clear(), haveBase_ = false; }   // a new match: no frame to unpack against

    private:
        ZSTD_DCtx *d_;
        std::vector<uint8_t> base_;
        uint32_t baseFrame_ = 0;
        bool haveBase_ = false;
    };
}
