// ABOUTME: Offline fingerprint of the native sound engine (wotm_snd.hpp) on the game's real banks and streams: a fixed script of plays,
// ABOUTME: parameter changes and stops, mixed frame by frame, hashed. The same script before and after a change must print the same hashes.
//   sndgolden <disc folder>        e.g. sndgolden disc   (reads disc/SND/*.BNK and disc/VAG/*.VPK; needs no game, runtime or window)
// One line per bank (hash of every sample mixed, the tick count and how many sounds were still playing at the end) and per stream, then a
// hash of them all. With a second argument "rollback" the script also goes back and forth through snapshots of the engine and checks that
// the redone frames mix the same samples.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "wotm_snd.hpp"

using namespace wotm::snd;

static std::vector<u8> readFile(const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Hash {
    uint64_t h = 1469598103934665603ull;
    void add(const void *p, size_t n) {
        const u8 *b = static_cast<const u8 *>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    }
    template <class T> void add(T v) { add(&v, sizeof v); }
};

// One frame: advances and drains what it mixed into the hash
static void frame(Engine &e, Hash &h) {
    e.advanceFrame(1);
    std::vector<s16> buf(2 * 800);
    e.mix(buf.data(), 800);
    h.add(buf.data(), buf.size() * sizeof(s16));
}

static std::vector<u8> g_stream;   // what the engine's reader returns for the stream being played (LSN 500)
static std::vector<u8> g_bank;     // and for the bank being played (LSN 100): the game's way to load a bank

int main(int argc, char **argv) {
    if (argc < 2) return std::fprintf(stderr, "usage: sndgolden <disc folder> [rollback]\n"), 2;
    const bool rollback = argc > 2 && std::strcmp(argv[2], "rollback") == 0;
    const std::filesystem::path disc = argv[1];
    Engine &e = Engine::get();
    e.setFrameLocked(true);
    e.setReader([](u32 lsn, u32 sectors, u8 *dst) {
        const std::vector<u8> &file = lsn == 100 ? g_bank : g_stream;
        if ((lsn != 500 && lsn != 100) || size_t(sectors) * 2048 > file.size()) return false;
        std::memcpy(dst, file.data(), size_t(sectors) * 2048);
        return true;
    });
    Hash all;
    int mismatches = 0;
    std::vector<std::filesystem::path> banks, streams;
    for (auto &ent : std::filesystem::directory_iterator(disc / "SND"))
        if (ent.path().extension() == ".BNK") banks.push_back(ent.path());
    for (auto &ent : std::filesystem::directory_iterator(disc / "VAG"))
        if (ent.path().extension() == ".VPK" && std::filesystem::file_size(ent.path()) < (8u << 20)) streams.push_back(ent.path());
    std::sort(banks.begin(), banks.end());
    std::sort(streams.begin(), streams.end());
    if (streams.size() > 6) streams.resize(6);
    wotm::rollback::State st;
    st.add(e.rollbackPiece());
    for (const auto &path : banks) {
        g_bank = readFile(path);
        g_bank.resize((g_bank.size() + 2047) / 2048 * 2048);
        const u32 bank = e.loadBank(100, 0);
        if (!bank) { std::fprintf(stderr, "FAILED %s\n", path.string().c_str()); return 1; }
        Hash h;
        const size_t n = e.bank(bank)->sounds.size();
        std::vector<u32> handles;
        // every sound, one every 3 frames, with a spread of volume, pan and pitch; a few get parameter changes, a pause and a stop
        for (size_t s = 0; s < n; ++s) {
            const s32 vol = 0x400 - 0x30 * s32(s % 7), pan = s % 3 == 0 ? -1 : s32((s * 47) % 360);
            handles.push_back(e.play(bank, int(s), vol, pan, s % 5 == 0 ? 300 : 0, s % 4 == 0 ? -4000 : 0));
            if (s % 5 == 2) e.setParams(handles.back(), 0x1d, 0x300, 90, 200, 5000);
            if (s % 11 == 4) e.pause(handles.back(), true);
            for (int f = 0; f < 3; ++f) frame(e, h);
            if (s % 11 == 4) e.pause(handles.back(), false);
            if (s % 13 == 6) e.stop(handles.back());
        }
        wotm::rollback::Snapshot snap;
        if (rollback) st.save(snap, 0);
        Hash run;
        for (int f = 0; f < 90; ++f) frame(e, run);
        h.add(run.h);
        if (rollback) {
            Hash redone;
            if (!st.load(snap)) { ++mismatches; std::printf("MISMATCH %s: the snapshot was refused\n", path.filename().string().c_str()); }
            for (int f = 0; f < 90; ++f) frame(e, redone);
            if (redone.h != run.h) { ++mismatches; std::printf("MISMATCH %s: the redone frames mix other samples\n", path.filename().string().c_str()); }
        }
        int playing = 0;
        for (u32 hd : handles) playing += e.playing(hd) ? 1 : 0;
        std::printf("%-14s sounds %3zu hash %016llx tick %u playing %d\n", path.filename().string().c_str(), n, (unsigned long long)h.h,
                    e.tickCount(), playing);
        all.add(h.h);
        all.add(e.tickCount());
        e.stopAll();
        e.unloadBank(bank);
    }
    for (const auto &path : streams) {
        g_stream = readFile(path);
        g_stream.resize((g_stream.size() + 2047) / 2048 * 2048);
        Hash h;
        const u32 m = e.playStream(500, 0x400, 0, 1);
        if (!m) { std::fprintf(stderr, "FAILED stream %s\n", path.string().c_str()); return 1; }
        e.waitStreams();
        auto step = [&](int f, Hash &out) {
            if (f == 40) e.setVolPan(m, 0x200, 90);
            if (f == 60) e.pause(m, true);
            if (f == 70) e.pause(m, false);
            frame(e, out);
        };
        wotm::rollback::Snapshot snap;
        Hash tail;
        for (int f = 0; f < 120; ++f) {
            if (rollback && f == 50) st.save(snap, 0);
            step(f, f >= 50 ? tail : h);
        }
        h.add(tail.h);
        if (rollback) {   // the frames from 50 on again, from the snapshot
            Hash redone;
            if (!st.load(snap)) { ++mismatches; std::printf("MISMATCH %s: the snapshot was refused\n", path.filename().string().c_str()); }
            for (int f = 50; f < 120; ++f) step(f, redone);
            if (redone.h != tail.h) { ++mismatches; std::printf("MISMATCH %s: the redone frames mix other samples\n", path.filename().string().c_str()); }
        }
        std::printf("%-14s stream hash %016llx tick %u playing %d\n", path.filename().string().c_str(), (unsigned long long)h.h,
                    e.tickCount(), e.playing(m) ? 1 : 0);
        all.add(h.h);
        e.stopAll();
    }
    std::printf("ALL %016llx\n", (unsigned long long)all.h);
    return mismatches ? 1 : 0;
}
