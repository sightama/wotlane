// ABOUTME: Rollback building blocks with no game in them: a snapshot made of named pieces of state (saved, restored and compared byte
// ABOUTME: by byte, naming the first piece and offset that differ) and the synctest schedule (every frame, go n frames back and redo them).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace wotm::rollback {

using Blob = std::shared_ptr<const std::vector<uint8_t>>;

// Serialized state: bytes, plus data that never changes once made (a music stream's samples), shared by every snapshot instead of
// copied each frame. A blob is stored as its index in the snapshot's table, which has an entry per blob saved, even when two are one
// buffer (two sounds sharing a load): the table's shape is then the state's, the same on every PC whatever loads it shared.
struct Writer {
    std::vector<uint8_t> &out;
    std::vector<Blob> &blobs;
    std::vector<uint8_t> *remade = nullptr;   // per blob: 1 when its piece makes it again itself (Snapshot::remade)

    void bytes(const void *p, size_t n) {
        const auto *b = static_cast<const uint8_t *>(p);
        out.insert(out.end(), b, b + n);
    }
    template <class T> void pod(const T &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        // padding bytes are indeterminate and a copy need not keep them, so equal states could save different bytes
        static_assert(std::is_scalar_v<T> || std::has_unique_object_representations_v<T>, "a saved struct must have no padding");
        bytes(&v, sizeof v);
    }
    // `remade`: the piece's load makes this blob again from the piece's own bytes when it comes without it (a stream it reads from the
    // disc, named by its place there)
    void blob(const Blob &b, bool remade = false) {
        pod(static_cast<uint32_t>(blobs.size()));
        blobs.push_back(b);
        if (this->remade) this->remade->push_back(remade ? 1 : 0);
    }
};

struct Reader {
    const uint8_t *p;
    const uint8_t *end;
    const std::vector<Blob> &blobs;
    bool ok = true;   // false once a read ran past the end (a snapshot that doesn't match the code reading it)

    void bytes(void *dst, size_t n) {
        if (n == 0) return;   // an empty vector's data() may be null, which memcpy and memset must not get
        if (ok && static_cast<size_t>(end - p) >= n) {
            std::memcpy(dst, p, n);
            p += n;
            return;
        }
        ok = false;
        std::memset(dst, 0, n);
    }
    template <class T> T pod() {
        static_assert(std::is_trivially_copyable_v<T>);
        T v;
        bytes(&v, sizeof v);
        return v;
    }
    template <class T> void pod(T &v) { v = pod<T>(); }
    // a count of items of at least `each` bytes that follow: 0 and not ok when the bytes left can't hold that many
    uint32_t count(size_t each) {
        const uint32_t n = pod<uint32_t>();
        if (ok && n <= static_cast<size_t>(end - p) / std::max<size_t>(each, 1)) return n;
        ok = false;
        return 0;
    }
    Blob blob() {
        const auto i = pod<uint32_t>();
        if (i < blobs.size()) return blobs[i];
        ok = false;
        return nullptr;
    }
};

// One part of the state: `save` appends it, `load` reads back exactly what `save` wrote. `address` is where byte 0 lives in the
// guest's memory map, so a difference in a RAM piece is reported as a guest address (kNoAddress: host state).
struct Piece {
    static constexpr uint32_t kNoAddress = 0xFFFFFFFFu;
    std::string name;
    std::function<void(Writer &)> save;
    std::function<void(Reader &)> load;
    uint32_t address = kNoAddress;
    bool paged = false;   // the State's paged memory (State::addPaged): its bytes live in Snapshot::paged
};

// Paged memory (State::addPaged) is copied in pages of this size; a store marks its page in the written-page flags
constexpr uint32_t kPageBytes = 4096;
// [from, to) byte offsets of the paged memory in use, page-aligned, in order; the first range starts at 0
using Ranges = std::vector<std::pair<uint32_t, uint32_t>>;

// A piece over a fixed block of memory (guest RAM, the CPU context, a host static)
inline Piece memoryPiece(std::string name, void *data, size_t size, uint32_t address = Piece::kNoAddress) {
    return {std::move(name), [data, size](Writer &w) { w.bytes(data, size); }, [data, size](Reader &r) { r.bytes(data, size); }, address};
}

struct Snapshot {
    uint32_t frame = 0;
    std::vector<uint8_t> bytes;
    std::vector<Blob> blobs;
    // per blob, 1 when its piece makes it again itself (Writer::blob): a drop-in state sends such a blob as neither bytes nor a place,
    // and the joiner's piece gets it null
    std::vector<uint8_t> remade;
    std::vector<size_t> ends;   // where each piece's bytes end
    // the paged memory's ranges, one after the other (the first range at offset 0), kept between saves: a save rewrites only the
    // pages written since this snapshot's last one
    std::vector<uint8_t> paged;
    Ranges pagedRanges;
    uint64_t pagedThrough = 0;          // pages with an epoch below this one hold what they held at the last save
    uint64_t pagedOwner = 0;            // the State that saved it (another one copies everything)
    mutable size_t pagedCopied = 0;     // pages the last save or load of this snapshot copied
};

class State {
public:
    State() : id_(nextId()) {}

    void add(Piece p) { pieces_.push_back(std::move(p)); }
    size_t size() const { return pieces_.size(); }
    const Piece &piece(size_t i) const { return pieces_[i]; }

    // Paged memory (guest RAM; one per State): `base` is the memory, `flags` one byte per page of it that every store sets to nonzero
    // (the runtime's written-page flags), `ranges` the parts in use at each save. A save copies the pages written since that
    // snapshot's last save; a load copies back the pages written since the snapshot was saved
    void addPaged(std::string name, uint8_t *base, uint8_t *flags, std::function<Ranges()> ranges, uint32_t address = 0) {
        paged_ = {base, flags, std::move(ranges)};
        Piece p{std::move(name), [](Writer &) {}, [](Reader &) {}, address};
        p.paged = true;
        pieces_.push_back(std::move(p));
    }

    // Every snapshot copies all of the paged memory at its next save and load (after a barrier, where host code may have written it
    // in ways nothing else here sees)
    void forgetPaged() { id_ = nextId(); }
    // the snapshot was saved by this State since its last forgetPaged (a save or load of it can copy only some pages)
    bool owns(const Snapshot &s) const { return s.pagedOwner == id_; }

    void save(Snapshot &s, uint32_t frame) const {
        s.frame = frame;
        s.bytes.clear();
        s.blobs.clear();
        s.remade.clear();
        s.ends.clear();
        Writer w{s.bytes, s.blobs, &s.remade};
        for (const Piece &p : pieces_) {
            if (p.paged) savePaged(s);
            p.save(w);
            s.ends.push_back(s.bytes.size());
        }
    }

    // false when a piece read a different size than its save wrote (the snapshot is then partly applied)
    bool load(const Snapshot &s) const {
        if (s.ends.size() != pieces_.size()) return false;
        size_t at = 0;
        for (size_t i = 0; i < pieces_.size(); ++i) {
            Reader r{s.bytes.data() + at, s.bytes.data() + s.ends[i], s.blobs};
            if (pieces_[i].paged) loadPaged(s);
            pieces_[i].load(r);
            if (!r.ok || r.p != r.end) return false;
            at = s.ends[i];
        }
        return true;
    }

    // The paged memory's address for byte `offset` of a snapshot's paged bytes
    static uint32_t pagedAddress(const Snapshot &s, size_t offset) {
        for (const auto &[from, to] : s.pagedRanges) {
            if (offset < to - from) return from + static_cast<uint32_t>(offset);
            offset -= to - from;
        }
        return Piece::kNoAddress;
    }

    // The first byte of a snapshot's paged bytes that differs from the memory now (kVerified: none), right after a save: a page written
    // without its flag (a host write the runtime's flags miss)
    static constexpr size_t kVerified = static_cast<size_t>(-1);
    size_t verify(const Snapshot &s) const {
        size_t at = 0;
        for (const auto &[from, to] : s.pagedRanges) {
            const uint8_t *live = paged_.base + from, *kept = s.paged.data() + at;
            if (std::memcmp(live, kept, to - from) != 0) return at + static_cast<size_t>(std::mismatch(kept, kept + (to - from), live).first - kept);
            at += to - from;
        }
        return kVerified;
    }

    struct Diff {
        bool equal = true;
        size_t piece = 0;    // the first piece that differs
        size_t offset = 0;   // its first differing byte
        size_t bytes = 0;    // how many of its bytes differ (its size when the sizes differ)
    };

    // a and b were saved from this State; a difference past the last piece (piece == size()) is in the shared data
    Diff compare(const Snapshot &a, const Snapshot &b) const {
        Diff d;
        if (a.ends.size() != b.ends.size())
            return {false, std::min(a.ends.size(), b.ends.size()), 0, 0};
        for (size_t i = 0; i < pieces_.size() && i < a.ends.size() && i < b.ends.size(); ++i) {
            if (pieces_[i].paged && (a.pagedRanges != b.pagedRanges || a.paged != b.paged)) {
                if (a.paged.size() != b.paged.size()) return {false, i, 0, std::max(a.paged.size(), b.paged.size())};
                const uint8_t *pa = a.paged.data(), *pb = b.paged.data();
                d = {false, i, static_cast<size_t>(std::mismatch(pa, pa + a.paged.size(), pb).first - pa), 0};
                for (size_t k = d.offset; k < a.paged.size(); ++k) d.bytes += pa[k] != pb[k];
                return d;
            }
            const size_t atA = i ? a.ends[i - 1] : 0, atB = i ? b.ends[i - 1] : 0;
            const size_t na = a.ends[i] - atA, nb = b.ends[i] - atB;
            const uint8_t *pa = a.bytes.data() + atA, *pb = b.bytes.data() + atB;
            if (na != nb) {
                const size_t n = std::min(na, nb);
                return {false, i, static_cast<size_t>(std::mismatch(pa, pa + n, pb).first - pa), std::max(na, nb)};
            }
            if (std::memcmp(pa, pb, na) != 0) {
                d.equal = false;
                d.piece = i;
                d.offset = static_cast<size_t>(std::mismatch(pa, pa + na, pb).first - pa);
                for (size_t k = d.offset; k < na; ++k) d.bytes += pa[k] != pb[k];
                return d;
            }
        }
        // the same data read twice (a stream started again in a redone frame) is two blobs with the same bytes
        const auto same = [](const Blob &x, const Blob &y) { return x == y || (x && y && *x == *y); };
        if (a.blobs.size() != b.blobs.size() || !std::equal(a.blobs.begin(), a.blobs.end(), b.blobs.begin(), same))
            d = {false, pieces_.size(), 0, 0};
        return d;
    }

private:
    struct Paged {
        uint8_t *base = nullptr;
        uint8_t *flags = nullptr;
        std::function<Ranges()> ranges;
    };

    static uint64_t nextId() {
        static uint64_t n = 0;
        return ++n;
    }

    static size_t bytes(const Ranges &r) {
        size_t n = 0;
        for (const auto &[from, to] : r) n += to - from;
        return n;
    }

    // the written-page flags of those ranges become the current epoch, and the epoch moves on: every page written since the last sweep
    // now has an epoch below the new one
    void sweep(const Ranges &r) const {
        for (const auto &[from, to] : r) {
            if (to / kPageBytes + 1 > epochs_.size()) epochs_.resize(to / kPageBytes + 1, 0);
            for (uint32_t pg = from / kPageBytes; pg * kPageBytes < to; ++pg)
                if (paged_.flags[pg]) {
                    paged_.flags[pg] = 0;
                    epochs_[pg] = epoch_;
                }
        }
        ++epoch_;
    }

    void savePaged(Snapshot &s) const {
        const Ranges r = paged_.ranges();
        if (s.pagedOwner != id_ || s.pagedRanges != r) {   // nothing in it can be trusted: everything is copied
            s.pagedOwner = id_;
            s.pagedRanges = r;
            s.paged.resize(bytes(r));
            s.pagedThrough = 0;
        }
        sweep(r);
        size_t at = 0, n = 0;
        for (const auto &[from, to] : r) {
            for (uint32_t a = from; a < to; a += kPageBytes)
                if (epochs_[a / kPageBytes] >= s.pagedThrough) {
                    std::memcpy(s.paged.data() + at + (a - from), paged_.base + a, std::min<uint32_t>(kPageBytes, to - a));
                    ++n;
                }
            at += to - from;
        }
        s.pagedThrough = epoch_;
        s.pagedCopied = n;
    }

    // the pages written since the snapshot come back, and count as written now for every other snapshot
    void loadPaged(const Snapshot &s) const {
        const bool all = s.pagedOwner != id_;
        sweep(s.pagedRanges);
        size_t at = 0, n = 0;
        for (const auto &[from, to] : s.pagedRanges) {
            for (uint32_t a = from; a < to; a += kPageBytes)
                if (all || epochs_[a / kPageBytes] >= s.pagedThrough) {
                    std::memcpy(paged_.base + a, s.paged.data() + at + (a - from), std::min<uint32_t>(kPageBytes, to - a));
                    epochs_[a / kPageBytes] = epoch_;
                    ++n;
                }
            at += to - from;
        }
        ++epoch_;
        s.pagedCopied = n;
    }

    std::vector<Piece> pieces_;
    uint64_t id_;
    Paged paged_;
    mutable std::vector<uint64_t> epochs_;   // per page: the epoch of its last write seen by a sweep or a load
    mutable uint64_t epoch_ = 1;   // 64 bits: never wraps
};

// GGPO's synctest, single player: at every frame boundary after n frames of history, the state is saved, the one from n frames
// back is restored and those n frames run again with the same inputs; back at the frame where it started, the state must equal
// the one saved there. A barrier (a stage load, a dialog loop: frames that are not boundaries of the fight loop) starts the
// history over, so a rollback never crosses one.
class SyncTest {
public:
    enum class Step {
        Save,          // save the state of this frame
        SaveAndBack,   // save it, then restore `back()` and run the frames up to this one again
        Resimulated,   // a frame on the way back to the target: nothing to do
        Compare,       // back at the target: compare the state with the one saved here
        Overshot,      // a redo reached a later frame than the target without passing it: it diverged (the history starts over)
    };

    explicit SyncTest(uint32_t frames) : n_(std::max<uint32_t>(frames, 1u)) {}
    uint32_t frames() const { return n_; }
    uint32_t slots() const { return n_ + 1u; }
    uint32_t slot(uint32_t frame) const { return frame % slots(); }
    bool resimulating() const { return resim_; }
    uint32_t target() const { return target_; }
    uint32_t back() const { return target_ - n_; }

    Step boundary(uint32_t frame) {
        if (resim_) {
            if (frame < target_) return Step::Resimulated;
            resim_ = false;
            if (frame != target_) started_ = false;
            return frame == target_ ? Step::Compare : Step::Overshot;
        }
        if (!started_) {
            started_ = true;
            first_ = frame;
        }
        if (frame - first_ < n_) return Step::Save;
        resim_ = true;
        target_ = frame;
        return Step::SaveAndBack;
    }

    // true when the barrier came in the middle of a resimulation: the original frames had none there, so the run diverged
    bool barrier() {
        const bool broke = resim_;
        started_ = resim_ = false;
        return broke;
    }

private:
    uint32_t n_;
    bool started_ = false, resim_ = false;
    uint32_t first_ = 0, target_ = 0;
};

}  // namespace wotm::rollback
