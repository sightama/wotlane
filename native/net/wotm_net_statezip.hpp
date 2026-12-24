// ABOUTME: A drop-in state compressed with zstd on its way (docs/ONLINE.md "Drop-in"): the donor packs it in MatchClient::sendSnapshot,
// ABOUTME: the receiver unpacks it in steps on its network thread, its size held to proto::kMaxSnapshot before anything is made for it.
#pragma once
#include "wotm_net_proto.hpp"
#include <zstd.h>
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace wotm_net::statezip
{
    // One zstd frame of the whole state: level 3, its size in the frame's header, a checksum of the content. The setting is fixed and the
    // zstd is the vendored one, so two donors pack the same state to the same bytes on every machine (the server compares donors'
    // copies byte for byte; Server::settleTransfer)
    constexpr int kLevel = 3;

    inline std::vector<uint8_t> pack(const std::vector<uint8_t> &raw)
    {
        std::vector<uint8_t> out(ZSTD_compressBound(raw.size()));
        ZSTD_CCtx *c = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, kLevel);
        ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1);
        ZSTD_CCtx_setParameter(c, ZSTD_c_contentSizeFlag, 1);
        const size_t n = ZSTD_compress2(c, out.data(), out.size(), raw.data(), raw.size());
        ZSTD_freeCCtx(c);
        out.resize(ZSTD_isError(n) ? 0 : n);
        return out;
    }

    // The receiver's side, in steps (MatchClient unpacks between its network polls, so no step holds the loop long). start refuses, with
    // `why`, bytes that are not exactly one zstd frame of a known size no larger than `maxRaw`, before making anything; step then
    // unpacks up to `maxOut` more bytes, and fails on a corrupt or cut stream (its checksum included)
    class Unpacker
    {
    public:
        enum class Step { More, Done, Failed };
        Unpacker() : d_(ZSTD_createDStream()) {}
        ~Unpacker() { ZSTD_freeDStream(d_); }
        Unpacker(const Unpacker &) = delete;
        Unpacker &operator=(const Unpacker &) = delete;

        bool start(const uint8_t *data, size_t n, size_t maxRaw, std::string &why)
        {
            in_ = {data, n, 0}, raw_.clear(), raw_.shrink_to_fit(), at_ = 0, why_.clear();
            if (n < 4 || (uint32_t(data[0]) | uint32_t(data[1]) << 8 | uint32_t(data[2]) << 16 | uint32_t(data[3]) << 24) != ZSTD_MAGICNUMBER)
                return fail("not a packed state", why);   // (a skippable frame, any other magic: no state)
            const unsigned long long size = ZSTD_getFrameContentSize(data, n);
            if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN)
                return fail("not a packed state", why);
            if (size > maxRaw)
                return fail("a packed state opening to " + std::to_string(size) + " bytes, past " + std::to_string(maxRaw), why);
            const size_t frame = ZSTD_findFrameCompressedSize(data, n);
            if (ZSTD_isError(frame) || frame != n)
                return fail(ZSTD_isError(frame) ? "a packed state cut short" : "bytes after the packed state", why);
            ZSTD_DCtx_reset(d_, ZSTD_reset_session_only);
            raw_.resize(static_cast<size_t>(size));
            return true;
        }
        Step step(size_t maxOut)
        {
            if (!why_.empty())
                return Step::Failed;
            ZSTD_outBuffer out{raw_.data(), std::min(raw_.size(), at_ + maxOut), at_};
            const size_t inBefore = in_.pos;
            const size_t r = ZSTD_decompressStream(d_, &out, &in_);
            const bool moved = in_.pos != inBefore || out.pos != at_;
            at_ = out.pos;
            if (ZSTD_isError(r))
                return failed(std::string("a corrupt packed state (") + ZSTD_getErrorName(r) + ")");
            if (r == 0)   // the frame ended: all of it, checksum checked
                return at_ == raw_.size() && in_.pos == in_.size ? Step::Done : failed("a packed state of the wrong size");
            if (!moved)   // all the input was given at the start: a step that takes none and makes none will never end the frame
                return failed("a packed state cut short");
            return Step::More;
        }
        std::vector<uint8_t> take() { return std::move(raw_); }
        const std::string &why() const { return why_; }
        size_t madeBytes() const { return raw_.size(); }

    private:
        bool fail(std::string w, std::string &why) { why_ = w, why = std::move(w); return false; }
        Step failed(std::string w)   // what it made is let go at once (up to the 16 MB limit)
        {
            why_ = std::move(w), raw_.clear(), raw_.shrink_to_fit(), at_ = 0;
            return Step::Failed;
        }
        ZSTD_DStream *d_;
        ZSTD_inBuffer in_{};
        std::vector<uint8_t> raw_;
        size_t at_ = 0;
        std::string why_;
    };
}
