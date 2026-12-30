// ABOUTME: Mid-fight drop-in's state transfer with no game in it: a donor's rollback snapshot encoded as what changed since the fight's
// ABOUTME: first frame (4 KB chunks and pages, streams by hash), and the joiner's decoder that rebuilds it over its own first frame.
#pragma once

#include "wotm_rollback.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace wotm::dropin
{
namespace rb = wotm::rollback;

// Two PCs that booted the same fight (the same build and configuration) hold the same state at its first frame, so what a joiner needs
// is only what changed since: the chunks of each piece and the pages of the paged RAM whose hash differs from that frame's, and the
// streams (blobs) the first frame didn't hold. The donor keeps the first frame's hashes (Baseline, about 100 KB for 49 MB of RAM) and its
// streams; the joiner keeps the whole first frame (its own snapshot) to rebuild over. A stream its piece reads from the disc itself
// (Snapshot::remade: the sound engine's, named by their place on the disc in the engine's own bytes) travels as nothing but that mark,
// and the joiner's engine starts its own load of it: what a donor sends never depends on how far its own load of a stream got, or
// whether it failed. Any other blob the first frame held travels as its place there, and one it did not as its bytes.
// A donor that holds the first frame's bytes too (the server's copy of the fight) sends each changed chunk and page XORed with its
// counterpart there (xorHeldPage, xorHeldPiece): most of a changed chunk is as it was, so the XOR is mostly zeros, which zstd packs
// far smaller. The state names the first frame it was built on (Baseline::firstFrameHash), and a joiner whose own differs
// refuses it: the chunks that did not travel, and the XORed ones that did, are rebuilt from the joiner's own first frame.
constexpr uint32_t kChunkBytes = rb::kPageBytes;
constexpr uint32_t kMaxPieceBytes = 64u << 20, kMaxPagedBytes = 128u << 20, kMaxRanges = 64, kMaxBlobs = 4096;

inline uint64_t hashOf(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a
    for (size_t i = 0; i < n; ++i)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

// the pieces' names and kinds, in order: two builds whose snapshots read alike
inline uint64_t layoutOf(const rb::State &st)
{
    uint64_t h = hashOf(nullptr, 0);
    for (size_t i = 0; i < st.size(); ++i)
    {
        const std::string &name = st.piece(i).name;
        h = hashOf(reinterpret_cast<const uint8_t *>(name.data()), name.size()) ^ (h * 31u) ^ (st.piece(i).paged ? 1u : 0u);
    }
    return h;
}

// piece i's bytes in a snapshot: [first, second)
inline std::pair<size_t, size_t> pieceSpan(const rb::Snapshot &s, size_t i) { return {i ? s.ends[i - 1] : 0u, s.ends[i]}; }

// the paged bytes' offset of guest address `a` in ranges `r`, or -1
inline long long pagedOffset(const rb::Ranges &r, uint32_t a)
{
    long long at = 0;
    for (const auto &[from, to] : r)
    {
        if (a >= from && a < to)
            return at + (a - from);
        at += to - from;
    }
    return -1;
}

struct Baseline
{
    uint64_t layout = 0;
    std::vector<size_t> sizes;                     // per piece, its bytes
    std::vector<std::vector<uint64_t>> chunks;     // per piece, the hash of each chunk
    rb::Ranges pagedRanges;
    std::vector<uint64_t> pages;                   // the hash of each page of the paged bytes, in range order
    std::vector<rb::Blob> blobs;                   // the streams (those not remade hashed when a state is encoded)
    std::vector<uint8_t> remade;                   // per stream, Snapshot::remade
    // the first frame's name, from the hashes above: its layout, piece sizes, chunks, paged ranges and pages. Not its streams: their
    // samples may still be loading at the first frame (a state names them by place, never by their samples)
    uint64_t firstFrameHash = 0;
};

namespace detail
{
inline uint64_t mix(uint64_t h, const void *p, size_t n) { return hashOf(static_cast<const uint8_t *>(p), n) ^ (h * 31u); }
}   // namespace detail

inline uint64_t firstFrameHashOf(const Baseline &b)
{
    uint64_t h = detail::mix(0u, &b.layout, sizeof b.layout);
    for (size_t i = 0; i < b.sizes.size(); ++i)
    {
        const uint64_t size = b.sizes[i];
        h = detail::mix(h, &size, sizeof size);
        h = detail::mix(h, b.chunks[i].data(), b.chunks[i].size() * sizeof(uint64_t));
    }
    for (const auto &[from, to] : b.pagedRanges)
        h = detail::mix(h, &from, sizeof from), h = detail::mix(h, &to, sizeof to);
    return detail::mix(h, b.pages.data(), b.pages.size() * sizeof(uint64_t));
}

// the donor's record of the fight's first frame (`s`, saved by `st`)
inline Baseline baselineOf(const rb::State &st, const rb::Snapshot &s)
{
    Baseline b;
    b.layout = layoutOf(st);
    for (size_t i = 0; i < s.ends.size(); ++i)
    {
        const auto [from, to] = pieceSpan(s, i);
        b.sizes.push_back(to - from);
        std::vector<uint64_t> h;
        for (size_t at = from; at < to; at += kChunkBytes)
            h.push_back(hashOf(s.bytes.data() + at, std::min<size_t>(kChunkBytes, to - at)));
        b.chunks.push_back(std::move(h));
    }
    b.pagedRanges = s.pagedRanges;
    for (size_t at = 0; at < s.paged.size(); at += kChunkBytes)
        b.pages.push_back(hashOf(s.paged.data() + at, std::min<size_t>(kChunkBytes, s.paged.size() - at)));
    b.blobs = s.blobs;
    b.remade = s.remade;
    b.firstFrameHash = firstFrameHashOf(b);
    return b;
}

// XORs `n` bytes at `dst` with `with`
inline void xorWith(uint8_t *dst, const uint8_t *with, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        dst[i] ^= with[i];
}

// A changed page at guest address `a` (`n` bytes, at `dst`) XORed with the first frame's page there (`first`: that frame's snapshot):
// the bytes of [a, a + n) inside the first frame's range that holds `a`. A page outside its ranges (RAM in use that grew) has no
// counterpart and stays as it is, as does the part of one past the end of that range. The donor applies it to what it sends and the
// joiner to what it gets, over the same first frame (the state's first-frame hash), so both pick the same bytes
inline void xorHeldPage(const rb::Snapshot &first, uint32_t a, uint8_t *dst, size_t n)
{
    size_t at = 0;
    for (const auto &[from, to] : first.pagedRanges)
    {
        if (a >= from && a < to)
        {
            const size_t off = at + (a - from);
            if (off < first.paged.size())
                xorWith(dst, first.paged.data() + off, std::min<size_t>({n, to - a, first.paged.size() - off}));
            return;
        }
        at += to - from;
    }
}

// A changed chunk of piece `i` (`n` bytes at offset `off` in the piece, at `dst`) XORed with the first frame's: only when the first
// frame's piece has the same size (one whose size changed travels as it is). The same rule on both sides, as xorHeldPage
inline void xorHeldPiece(const rb::Snapshot &first, size_t i, size_t size, size_t off, uint8_t *dst, size_t n)
{
    if (i >= first.ends.size())
        return;
    const auto [from, to] = pieceSpan(first, i);
    if (to - from == size && off + n <= size)
        xorWith(dst, first.bytes.data() + from + off, n);
}

namespace detail
{
struct Out
{
    std::vector<uint8_t> b;
    void bytes(const void *p, size_t n) { b.insert(b.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n); }
    template <class T> void pod(T v) { bytes(&v, sizeof v); }
};

struct In
{
    const uint8_t *p, *end;
    bool ok = true;
    bool take(void *dst, size_t n)
    {
        if (!ok || static_cast<size_t>(end - p) < n)
            return ok = false;
        std::memcpy(dst, p, n);
        p += n;
        return true;
    }
    template <class T> T pod()
    {
        T v{};
        take(&v, sizeof v);
        return v;
    }
    const uint8_t *skip(size_t n)
    {
        if (!ok || static_cast<size_t>(end - p) < n)
        {
            ok = false;
            return nullptr;
        }
        const uint8_t *at = p;
        p += n;
        return at;
    }
};
}   // namespace detail

constexpr char kMagic[4] = {'W', 'D', 'I', '3'};
constexpr uint8_t kBlobBytes = 0, kBlobHeld = 1, kBlobRemade = 2;   // how a stream travels (encode)
constexpr uint8_t kPlain = 0, kXored = 1;                            // how the changed chunks and pages travel (encode)

// "WDI3", frame, layout, the first frame's hash (Baseline::firstFrameHash), kPlain or kXored, then per piece: a plain piece's size and
// its changed chunks (index, bytes), or the paged RAM's ranges and its changed pages (guest address, bytes), with kXored each XORed
// with its counterpart in the first frame where it has one (xorHeldPage, xorHeldPiece); then each stream: its hash, its size and how
// it travels (kBlobBytes: its bytes follow, kBlobHeld: its place in the first frame follows, kBlobRemade: nothing, and hash 0).
// `first`: the first frame's snapshot `base` was made from, to send kXored; null sends kPlain
inline std::vector<uint8_t> encode(const rb::State &st, const rb::Snapshot &s, const Baseline &base, const rb::Snapshot *first = nullptr)
{
    detail::Out o;
    o.bytes(kMagic, sizeof kMagic);
    o.pod<uint32_t>(s.frame);
    o.pod<uint64_t>(layoutOf(st));
    o.pod<uint64_t>(base.firstFrameHash);
    o.pod<uint8_t>(first ? kXored : kPlain);
    o.pod<uint32_t>(static_cast<uint32_t>(s.ends.size()));
    for (size_t i = 0; i < s.ends.size(); ++i)
    {
        if (st.piece(i).paged)
        {
            o.pod<uint32_t>(static_cast<uint32_t>(s.pagedRanges.size()));
            for (const auto &[from, to] : s.pagedRanges)
                o.pod<uint32_t>(from), o.pod<uint32_t>(to);
            std::vector<uint32_t> changed;
            size_t at = 0;
            for (const auto &[from, to] : s.pagedRanges)
                for (uint32_t a = from; a < to; a += kChunkBytes, at += kChunkBytes)
                {
                    const size_t n = std::min<size_t>(kChunkBytes, to - a);
                    const long long was = pagedOffset(base.pagedRanges, a);
                    if (was < 0 || was % kChunkBytes != 0 || static_cast<size_t>(was / kChunkBytes) >= base.pages.size() ||
                        base.pages[static_cast<size_t>(was / kChunkBytes)] != hashOf(s.paged.data() + at, n))
                        changed.push_back(a);
                }
            o.pod<uint32_t>(static_cast<uint32_t>(changed.size()));
            for (uint32_t a : changed)
            {
                const long long off = pagedOffset(s.pagedRanges, a);
                const auto range = std::find_if(s.pagedRanges.begin(), s.pagedRanges.end(), [a](const auto &r) { return a >= r.first && a < r.second; });
                const size_t n = std::min<size_t>(kChunkBytes, range->second - a);
                o.pod<uint32_t>(a);
                o.bytes(s.paged.data() + off, n);
                if (first)
                    xorHeldPage(*first, a, o.b.data() + o.b.size() - n, n);
            }
            continue;
        }
        const auto [from, to] = pieceSpan(s, i);
        const size_t size = to - from;
        o.pod<uint32_t>(static_cast<uint32_t>(size));
        const bool sameSize = i < base.sizes.size() && base.sizes[i] == size;
        std::vector<uint32_t> changed;
        for (size_t at = 0, c = 0; at < size; at += kChunkBytes, ++c)
            if (!sameSize || base.chunks[i][c] != hashOf(s.bytes.data() + from + at, std::min<size_t>(kChunkBytes, size - at)))
                changed.push_back(static_cast<uint32_t>(c));
        o.pod<uint32_t>(static_cast<uint32_t>(changed.size()));
        for (uint32_t c : changed)
        {
            const size_t at = static_cast<size_t>(c) * kChunkBytes, n = std::min<size_t>(kChunkBytes, size - at);
            o.pod<uint32_t>(c);
            o.bytes(s.bytes.data() + from + at, n);
            if (first)
                xorHeldPiece(*first, i, size, at, o.b.data() + o.b.size() - n, n);
        }
    }
    o.pod<uint32_t>(static_cast<uint32_t>(s.blobs.size()));
    // the first frame's blobs that are not remade (a remade one's samples may still be loading, or never come: they are not hashed)
    std::vector<uint64_t> baseHashes;
    std::vector<size_t> basePlaces;
    for (size_t i = 0; i < base.blobs.size(); ++i)
        if (!(i < base.remade.size() && base.remade[i]))
            baseHashes.push_back(base.blobs[i] ? hashOf(base.blobs[i]->data(), base.blobs[i]->size()) : 0u), basePlaces.push_back(i);
    for (size_t i = 0; i < s.blobs.size(); ++i)
    {
        const rb::Blob &blob = s.blobs[i];
        if (i < s.remade.size() && s.remade[i])
        {
            o.pod<uint64_t>(0u);
            o.pod<uint32_t>(blob ? static_cast<uint32_t>(blob->size()) : 0u);
            o.pod<uint8_t>(kBlobRemade);
            continue;
        }
        const uint64_t h = blob ? hashOf(blob->data(), blob->size()) : 0u;
        const auto at = std::find(baseHashes.begin(), baseHashes.end(), h);
        const bool held = at != baseHashes.end();
        o.pod<uint64_t>(h);
        o.pod<uint32_t>(blob ? static_cast<uint32_t>(blob->size()) : 0u);
        o.pod<uint8_t>(held ? kBlobHeld : kBlobBytes);
        if (held)   // its place in the first frame, which the joiner holds alike, so it needs none of the samples to find it
            o.pod<uint32_t>(static_cast<uint32_t>(basePlaces[size_t(at - baseHashes.begin())]));
        else if (blob)
            o.bytes(blob->data(), blob->size());
    }
    return std::move(o.b);
}

// Rebuilds the donor's snapshot over `base` (this PC's own snapshot of the fight's first frame, saved by `st`, whose
// Baseline::firstFrameHash is `firstFrameHash`) into `out`, for st.load. False, with `why`, for a state another build wrote, one built
// on another first frame or one that is damaged: every count, size, index and address is checked, and the paged ranges (where st.load
// writes the paged memory) start at 0 and end within `pagedLimit`, the bytes of this PC's paged memory. A kXored state's chunks and
// pages are XORed again with `base` by the donor's rule (xorHeldPage, xorHeldPiece), which reads only what `base` holds
inline bool decode(const rb::State &st, const rb::Snapshot &base, uint64_t firstFrameHash, uint32_t pagedLimit, const uint8_t *data,
                   size_t n, rb::Snapshot &out, std::string &why)
{
    auto fail = [&why](const char *w) {
        why = w;
        return false;
    };
    detail::In in{data, data + n};
    char magic[4] = {};
    in.take(magic, sizeof magic);
    if (!in.ok || std::memcmp(magic, kMagic, sizeof kMagic) != 0)
        return fail("not a drop-in state");
    out = rb::Snapshot{};
    out.frame = in.pod<uint32_t>();
    if (in.pod<uint64_t>() != layoutOf(st))
        return fail("the state comes from another build (its pieces differ)");
    if (in.pod<uint64_t>() != firstFrameHash)
        return fail("the state was built on another first frame");
    const uint8_t kind = in.pod<uint8_t>();
    if (!in.ok || kind > kXored)
        return fail("bad state kind");
    const bool xored = kind == kXored;
    if (in.pod<uint32_t>() != st.size() || base.ends.size() != st.size())
        return fail("the state comes from another build (its piece count differs)");
    for (size_t i = 0; i < st.size(); ++i)
    {
        if (st.piece(i).paged)
        {
            const uint32_t ranges = in.pod<uint32_t>();
            if (!in.ok || ranges > kMaxRanges)
                return fail("bad paged ranges");
            size_t total = 0;
            for (uint32_t r = 0; r < ranges; ++r)
            {
                const uint32_t from = in.pod<uint32_t>(), to = in.pod<uint32_t>();
                const bool first = out.pagedRanges.empty();
                if (!in.ok || from >= to || from % kChunkBytes || to % kChunkBytes || to > pagedLimit || (first && from != 0u) ||
                    (!first && from < out.pagedRanges.back().second) || (total += to - from) > kMaxPagedBytes)
                    return fail("bad paged ranges");
                out.pagedRanges.push_back({from, to});
            }
            out.paged.assign(total, 0);
            size_t at = 0;
            for (const auto &[from, to] : out.pagedRanges)   // this PC's first frame, where it has the page
                for (uint32_t a = from; a < to; a += kChunkBytes, at += kChunkBytes)
                {
                    const long long was = pagedOffset(base.pagedRanges, a);
                    if (was < 0)
                        continue;
                    const size_t len = std::min<size_t>({kChunkBytes, to - a, base.paged.size() - static_cast<size_t>(was)});
                    std::memcpy(out.paged.data() + at, base.paged.data() + was, len);
                }
            const uint32_t pages = in.pod<uint32_t>();
            if (!in.ok || pages > total / kChunkBytes + out.pagedRanges.size())
                return fail("bad page count");
            for (uint32_t k = 0; k < pages; ++k)
            {
                const uint32_t a = in.pod<uint32_t>();
                const auto range = std::find_if(out.pagedRanges.begin(), out.pagedRanges.end(), [a](const auto &r) { return a >= r.first && a < r.second; });
                if (!in.ok || range == out.pagedRanges.end() || (a - range->first) % kChunkBytes)
                    return fail("bad page address");
                const size_t len = std::min<size_t>(kChunkBytes, range->second - a);
                const uint8_t *src = in.skip(len);
                if (!src)
                    return fail("cut short");
                uint8_t *dst = out.paged.data() + pagedOffset(out.pagedRanges, a);
                std::memcpy(dst, src, len);
                if (xored)
                    xorHeldPage(base, a, dst, len);
            }
            out.ends.push_back(out.bytes.size());
            continue;
        }
        const uint32_t size = in.pod<uint32_t>();
        if (!in.ok || size > kMaxPieceBytes)
            return fail("bad piece size");
        const auto [from, to] = pieceSpan(base, i);
        const size_t at = out.bytes.size();
        if (to - from == size)
            out.bytes.insert(out.bytes.end(), base.bytes.begin() + static_cast<std::ptrdiff_t>(from), base.bytes.begin() + static_cast<std::ptrdiff_t>(to));
        else
            out.bytes.resize(at + size, 0);
        const uint32_t chunks = in.pod<uint32_t>(), most = (size + kChunkBytes - 1) / kChunkBytes;
        if (!in.ok || chunks > most)
            return fail("bad chunk count");
        for (uint32_t k = 0; k < chunks; ++k)
        {
            const uint32_t c = in.pod<uint32_t>();
            if (!in.ok || c >= most)
                return fail("bad chunk index");
            const size_t off = static_cast<size_t>(c) * kChunkBytes, len = std::min<size_t>(kChunkBytes, size - off);
            const uint8_t *src = in.skip(len);
            if (!src)
                return fail("cut short");
            std::memcpy(out.bytes.data() + at + off, src, len);
            if (xored)
                xorHeldPiece(base, i, size, off, out.bytes.data() + at + off, len);
        }
        out.ends.push_back(out.bytes.size());
    }
    const uint32_t blobs = in.pod<uint32_t>();
    if (!in.ok || blobs > kMaxBlobs)
        return fail("bad stream count");
    for (uint32_t k = 0; k < blobs; ++k)
    {
        const uint64_t h = in.pod<uint64_t>();
        const uint32_t size = in.pod<uint32_t>();
        const uint8_t how = in.pod<uint8_t>();
        if (!in.ok || size > kMaxPieceBytes || how > kBlobRemade)
            return fail("bad stream");
        out.remade.push_back(how == kBlobRemade ? 1 : 0);
        if (how == kBlobRemade)   // this PC's piece makes it again from the piece's own bytes (its own load of the stream)
        {
            out.blobs.push_back(nullptr);
            continue;
        }
        if (how == kBlobHeld)
        {
            // the stream at that place of this PC's own first frame: its samples may still be loading (they fill the same buffer in
            // place), and they are only what the stream sounds like, so they are not compared here. The place names the same stream
            // on every PC: a snapshot's table has an entry per stream saved (rb::Writer::blob), whatever loads two sounds shared
            const uint32_t at = in.pod<uint32_t>();
            if (!in.ok || at >= base.blobs.size() || !base.blobs[at] || base.blobs[at]->size() != size)
                return fail("a stream this PC's first frame doesn't hold");
            out.blobs.push_back(base.blobs[at]);
            continue;
        }
        const uint8_t *src = in.skip(size);
        if (!src || hashOf(src, size) != h)
            return fail("bad stream bytes");
        out.blobs.push_back(std::make_shared<const std::vector<uint8_t>>(src, src + size));
    }
    if (!in.ok || in.p != in.end)
        return fail("cut short or too long");
    return true;
}

constexpr uint32_t kNoFrame = 0xFFFFFFFFu;

// What a member does about the server's ask for the room's state at a frame, at each of rtMain's frame boundaries. Without rollback the
// live state at the asked frame's boundary is the room's: saved and sent there (Send). With rollback that boundary may run on predicted
// inputs, and a redo can pass it again after a wrong one: the live state is kept at every pass of that boundary (Keep, the latest pass
// wins) and the kept one goes out once the frame is final, every input up to it arrived and every prediction before it checked
// (SendKept). An ask whose frame this PC passed before the ask came can't be answered (Late: the server compares two members' states
// of that very frame); with rollback that is known only once the frame is final, since a redo may still pass it. An ask is answered once; it stays up until the state is handed over.
class DonorAnswer
{
public:
    enum class Step
    {
        None,
        Keep,       // save the live state of this boundary, to send later
        Send,       // save the live state of this boundary and send it
        SendKept,   // send the state kept at the asked frame's boundary
        Late,       // the asked frame went by before the ask: nothing to send
    };

    // `asked`: the server's ask (kNoFrame: none); `frame`: this boundary's; `redo`: a frame run again by a rollback; `rollback`: this PC
    // runs the rollback netcode; `askedFinal`: the asked frame is final
    Step boundary(uint32_t asked, uint32_t frame, bool redo, bool rollback, bool askedFinal)
    {
        if (asked == kNoFrame || asked == answered_)
            return Step::None;
        if (!rollback)
        {
            if (redo || frame < asked)
                return Step::None;
            answered_ = asked;
            return frame == asked ? Step::Send : Step::Late;
        }
        if (frame == asked)
        {
            kept_ = asked;
            return Step::Keep;
        }
        if (redo || frame < asked)
            return Step::None;
        if (!askedFinal)   // a redo may still pass the frame asked (an ask delayed on the way)
            return Step::None;
        answered_ = asked;
        if (kept_ != asked)
            return Step::Late;
        kept_ = kNoFrame;
        return Step::SendKept;
    }

private:
    uint32_t answered_ = kNoFrame;   // the ask answered last
    uint32_t kept_ = kNoFrame;       // the frame whose live state is kept for the ask up
};
}   // namespace wotm::dropin
