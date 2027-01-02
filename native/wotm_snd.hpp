// wotm_snd.hpp: native sound for War of the Monsters, with no emulated IOP or SPU2.
//
// The game talks to the 989snd driver (which runs on the IOP) through the `snd_*` functions of the EE's lib989snd. The runtime replaces those
// functions with hooks (wotm_live.inc, always on) that call this engine: .BNK banks are read from disc, sounds are executed
// grain by grain as in 989snd, and the SPU2 ADPCM voices are mixed here, at 48 kHz, into a raylib AudioStream.
// Formats and API in docs/FORMATOS.md ("Sound") and tools/snd989.py.
//
// The effects engine (grains, SPU2 ADSR envelope, LFO, volume/pan) follows OpenGOAL's 989snd reimplementation
// (github.com/open-goal/jak-project, game/sound/989snd and game/sound/common; Copyright 2021-2024 Ziemas, ISC license), adapted
// to WotM's SBlk version 1 format and trimmed to what the game's banks use. No reverb.
//
// Usage: Engine::get().setReader(...) (reads sectors by LSN), startOutput() after InitAudioDevice, and the API below
// (mirrors the snd_* functions). mix() can be called directly to record to a file (native/sndplay.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "wotm_rollback.hpp"
#include "wotm_guestmem.hpp"

namespace wotm::snd {

using u8 = uint8_t;
using s8 = int8_t;
using u16 = uint16_t;
using s16 = int16_t;
using u32 = uint32_t;
using s32 = int32_t;

constexpr int kRate = 48000;          // SPU2 rate
constexpr int kTickSamples = 200;     // sounds advance at 240 Hz (48000 / 240)
constexpr s32 kVolumeDontChange = 0x7fffffff;
constexpr s32 kPanReset = -1;
constexpr s32 kPanDontChange = -2;

// The engine's state is a plain struct of fixed-size tables (EngineState below), so these are its capacities. A sound or voice that finds
// its table full is not started (Engine::refused counts them). 989snd's SPU2 has 48 voices.
constexpr int kMaxVoices = 128;       // SPU2 voices in use (bank tones and stream channels)
constexpr int kMaxSounds = 128;       // playing sounds: the ones the game started, their child sounds and streams
constexpr int kMaxSoundVoices = 24;   // voices one bank sound holds at once (a sound has at most 22 tone grains)
constexpr int kMaxChildren = 8;       // child sounds one bank sound holds at once
constexpr int kGameBanks = 32;        // banks the game has loaded at once (handle 0x10000 + n goes in table slot n % 32)
constexpr int kHostBanks = 8;         // banks the port loads for itself (the pause panel's, the narrator's cry)
constexpr int kModBanks = 6;          // the last host slots: the custom monsters' own banks (loadModBank), with handles of their own
constexpr int kPortBanks = kHostBanks - kModBanks;   // the port's own banks (the pause panel's, the narrator's cry)
constexpr int kBankSlots = kGameBanks + kHostBanks;
constexpr int kHostSounds = 8;        // the last of the sound table and the last 24 voices belong to the port's own sounds: they are not in a snapshot
constexpr int kHostVoices = 24;
constexpr int kMaxCycle = 16;         // RAND_PLAY and PLAY_CYCLE grains of one bank (the game's banks have at most 12)
constexpr u32 kGameBankBase = 0x10000, kHostBankBase = 0x40000000, kModBankBase = 0x50000000;   // mod bank n: kModBankBase + n
constexpr size_t kStateHeaderBytes = 8;   // what a saved state starts with: a tag and the state's size, so another version's is refused
constexpr u32 kStateTag = 0x31444e53;       // "SND1"
constexpr u32 kRetireFrames = 128;    // game frames the engine keeps a bank the game unloaded (a rollback can go back to before that)

// The gSoundBanks entry a monster type's sounds play from (SoundManager::loadMonsterBank: type 6 has none; BANK_MECH for Goliath,
// BANK_FINAL for Jelly and the final form); -1 for none
inline int monsterBankSlot(u32 type) {
    if (type >= 1 && type <= 11 && type != 6) return int(type) - 1;
    return type == 13 ? 22 : type == 14 || type == 15 ? 24 : -1;
}
// A custom's own bank put in a gSoundBanks entry (at `table`, guest RAM) around one of its sound calls. A monster without its own bank
// called inside another's swap (a game monster of the same type) gets the game's bank back; each swap puts back what it found.
struct BankSwaps {
    struct Swap { int slot = -1; u32 prev = 0; };
    u32 real[32] = {};   // the game's entry while a swap of that entry is open
    int depth[32] = {};
    // want: the custom's bank handle, 0 for a monster without one. false: nothing swapped
    bool swap(u8 *ram, u32 table, int slot, u32 want, Swap &s) {
        if (slot < 0 || slot >= 32) return false;
        if (!want && depth[slot]) want = real[slot];
        if (!want) return false;
        const u32 a = table + 4u * u32(slot);
        std::memcpy(&s.prev, ram + a, 4);
        s.slot = slot;
        if (!depth[slot]++) real[slot] = s.prev;
        guestmem::put<u32>(ram, a, want);
        return true;
    }
    void unswap(u8 *ram, u32 table, const Swap &s) {
        if (s.slot < 0) return;
        guestmem::put<u32>(ram, table + 4u * u32(s.slot), s.prev);
        --depth[s.slot];
    }
};

inline u16 rd16(const u8 *p) { return u16(p[0] | (p[1] << 8)); }
inline u32 rd32(const u8 *p) { return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24); }

// ---------------------------------------------------------------- bank (.BNK = SBlk version 1)

struct Tone {
    s8 priority, vol, centerNote, centerFine;
    s16 pan;
    s8 mapLow, mapHigh, pbLow, pbHigh;
    u16 adsr1, adsr2, flags;
    u32 sample;   // offset into the bank's sample block
};

enum Grain_ : u32 {
    G_NULL = 0, G_TONE = 1, G_XREF_ID = 2, G_XREF_NUM = 3, G_LFO = 4, G_STARTCHILD = 5, G_STOPCHILD = 6, G_PLUGIN = 7,
    G_BRANCH = 8, G_TONE2 = 9, G_CONTROL_NULL = 20, G_LOOP_START = 21, G_LOOP_END = 22, G_LOOP_CONTINUE = 23, G_STOP = 24,
    G_RAND_PLAY = 25, G_RAND_DELAY = 26, G_RAND_PB = 27, G_PB = 28, G_ADD_PB = 29, G_SET_REG = 30, G_SET_REG_RAND = 31,
    G_INC_REG = 32, G_DEC_REG = 33, G_TEST_REG = 34, G_MARKER = 35, G_GOTO_MARKER = 36, G_GOTO_RANDOM_MARKER = 37,
    G_WAIT_ALL_VOICES = 38, G_PLAY_CYCLE = 39, G_ADD_REG = 40, G_KEY_OFF = 41, G_KILL_VOICES = 42, G_ON_STOP_MARKER = 43,
    G_COPY_REG = 44,
};

// v1 grain: 0x28 bytes = type, delay (240 Hz ticks) and 0x20 bytes of parameters
struct Grain {
    u32 type = 0;
    s32 delay = 0;
    u8 raw[0x20] = {};
    s16 cycleSlot = -1;   // RAND_PLAY and PLAY_CYCLE keep their last choice in the engine's state: this grain's place in the bank's row
    s16 param(int i) const { return s16(rd16(raw + 2 * i)); }
    void setParam(int i, s16 v) { raw[2 * i] = u8(v); raw[2 * i + 1] = u8(u16(v) >> 8); }
    s32 i32(int o) const { return s32(rd32(raw + o)); }
    Tone tone() const {
        Tone t;
        t.priority = s8(raw[0]); t.vol = s8(raw[1]); t.centerNote = s8(raw[2]); t.centerFine = s8(raw[3]);
        t.pan = s16(rd16(raw + 4));
        t.mapLow = s8(raw[6]); t.mapHigh = s8(raw[7]); t.pbLow = s8(raw[8]); t.pbHigh = s8(raw[9]);
        t.adsr1 = rd16(raw + 10); t.adsr2 = rd16(raw + 12); t.flags = rd16(raw + 14);
        t.sample = rd32(raw + 16);
        return t;
    }
};

struct Sfx {
    s8 vol = 0, group = 0;
    s16 pan = 0;
    s8 instanceLimit = 0;
    u16 flags = 0;   // 1 = loop
    std::vector<Grain> grains;
};

struct Bank {
    std::string id;           // "SHEL", "GMON"... (BankID reversed)
    std::vector<Sfx> sounds;
    std::vector<u8> samples;  // SPU2 ADPCM (what 989snd copies into SRAM)
    int cycleGrains = 0;      // grains with a cycleSlot

    // File: u32 type, u32 nChunks, {offset, size} x n; chunk 0 = SBlk, chunk 1 = samples
    static std::unique_ptr<Bank> parse(const u8 *d, size_t n) {
        if (n < 0x18 || rd32(d + 4) < 2) return nullptr;
        const u32 bOff = rd32(d + 8), bSize = rd32(d + 12), sOff = rd32(d + 16), sSize = rd32(d + 20);
        if (uint64_t(bOff) + bSize > n || uint64_t(sOff) + sSize > n || bSize < 0x3c) return nullptr;
        const u8 *b = d + bOff;
        if (std::memcmp(b, "SBlk", 4) != 0 || rd32(b + 4) != 1) return nullptr;
        auto bank = std::make_unique<Bank>();
        for (int i = 3; i >= 0; --i)
            if (b[12 + i]) bank->id += char(b[12 + i]);
        const int nSounds = s16(rd16(b + 0x16));
        const u32 firstSound = rd32(b + 0x1c), firstGrain = rd32(b + 0x20);
        bank->sounds.resize(std::max(nSounds, 0));
        for (int i = 0; i < nSounds; ++i) {
            const u32 o = firstSound + 12u * u32(i);
            if (o + 12 > bSize) return nullptr;
            Sfx &s = bank->sounds[size_t(i)];
            s.vol = s8(b[o]); s.group = s8(b[o + 1]); s.pan = s16(rd16(b + o + 2));
            const int ng = s8(b[o + 4]);
            s.instanceLimit = s8(b[o + 5]); s.flags = rd16(b + o + 6);
            const u32 fg = firstGrain + rd32(b + o + 8);
            for (int g = 0; g < ng; ++g) {
                const u32 go = fg + 0x28u * u32(g);
                if (go + 0x28 > bSize) return nullptr;
                Grain gr;
                gr.type = rd32(b + go);
                gr.delay = s32(rd32(b + go + 4));
                std::memcpy(gr.raw, b + go + 8, sizeof gr.raw);
                if ((gr.type == G_RAND_PLAY || gr.type == G_PLAY_CYCLE) && bank->cycleGrains < kMaxCycle) gr.cycleSlot = s16(bank->cycleGrains++);
                s.grains.push_back(gr);
            }
        }
        bank->samples.assign(d + sOff, d + sOff + sSize);
        return bank;
    }
};

// ---------------------------------------------------------------- 989snd tables and conversions

struct VolPair { s16 left = 0, right = 0; };

inline const std::array<VolPair, 181> &panTable() {   // normalPanTable: 0x3fff * (cos, sin) from 0 to 90 degrees
    static const std::array<VolPair, 181> t = [] {
        std::array<VolPair, 181> r{};
        for (int i = 0; i <= 180; ++i) {
            const double a = i * 3.14159265358979323846 / 360.0;
            r[size_t(i)] = {s16(std::lround(0x3fff * std::cos(a))), s16(std::lround(0x3fff * std::sin(a)))};
        }
        return r;
    }();
    return t;
}

inline const std::array<s16, 2048> &lfoSine() {
    static const std::array<s16, 2048> t = [] {
        std::array<s16, 2048> r{};
        for (int i = 0; i < 2048; ++i) r[size_t(i)] = s16(std::lround(32767 * std::cos(i * 2 * 3.14159265358979323846 / 2048)));
        return r;
    }();
    return t;
}

// SPU2 pitch register (0x1000 = native 48 kHz rate). Negative CenterNote = PS2 note (48 kHz); positive = PS1 note (44.1 kHz).
// As in sceSdNote2Pitch, CenterFine is ADDED to fine (SHELLMUS: note 60, center -62/66 -> 44058 Hz, the sample's rate).
inline u16 note2Pitch(s8 centerNote, s8 centerFine, int note, int fine) {
    const bool ps1 = centerNote >= 0;
    const int cn = ps1 ? centerNote : -centerNote;
    const double semis = (note - cn) + (fine + centerFine) / 128.0;
    double p = 4096.0 * std::pow(2.0, semis / 12.0);
    if (ps1) p = p * 44100.0 / 48000.0;
    return u16(std::clamp(p, 0.0, 65535.0));
}

inline std::pair<int, int> pitchBend(const Tone &t, int pb, int pm, int note, int fine) {
    const s32 base = (note << 7) + fine + pm;
    const s32 v = pb >= 0 ? t.pbHigh * (pb << 7) / 0x7fff + base : t.pbLow * (pb << 7) / 0x8000 + base;
    return {v / 128, v % 128};
}

// ---------------------------------------------------------------- SPU2 ADSR envelope

struct Adsr {
    enum Phase : u32 { Attack, Decay, Sustain, Release, Stopped };
    u32 reg = 0;   // ADSR1 | ADSR2 << 16
    Phase phase = Stopped;
    s32 level = 0, target = 0;
    u32 counter = 0;
    u8 shift = 0;
    s8 step = 0;
    u8 exp = 0, decrease = 0;

    u32 bits(int lo, int n) const { return (reg >> lo) & ((1u << n) - 1); }
    // what the counter gains per sample at the current level (at least 2)
    u32 counterStep() const {
        u32 cStep = 0x800000;
        const s32 sh = shift - 11;
        if (sh > 0) cStep >>= sh;
        if (exp && !decrease && level > 0x6000) cStep >>= 2;
        return cStep;
    }
    void stepEnv() {
        const u32 cStep = counterStep();
        s16 st = s16(step << std::max(0, 11 - shift));
        if (exp && decrease) st = s16((st * level) >> 15);
        counter += cStep;
        if (counter >= 0x800000) {
            counter = 0;
            level = std::clamp<s32>(level + st, 0, 0x7fff);
        }
    }
    void update() {
        switch (phase) {
        case Attack: exp = u8(bits(15, 1)); decrease = 0; shift = u8(bits(10, 5)); step = s8(7 - bits(8, 2)); target = 0x7fff; break;
        case Decay: exp = 1; decrease = 1; shift = u8(bits(4, 4)); step = -8; target = s32(bits(0, 4) + 1) << 11; break;
        case Sustain:
            exp = u8(bits(31, 1)); decrease = u8(bits(30, 1)); shift = u8(bits(24, 5));
            step = decrease ? s8(-8 + int(bits(22, 2))) : s8(7 - int(bits(22, 2)));
            target = 0;
            break;
        case Release: exp = u8(bits(21, 1)); decrease = 1; shift = u8(bits(16, 5)); step = -8; target = 0; break;
        default: break;
        }
    }
    void run() {
        if (phase == Stopped) return;
        stepEnv();
        if (phase == Sustain) return;
        if ((!decrease && level >= target) || (decrease && level <= target)) {
            phase = phase == Attack ? Decay : phase == Decay ? Sustain : Stopped;
            update();
        }
    }
    // `n` samples of run() at once, the same state after them: the samples where the counter can't reach its overflow (so neither the
    // level nor, the phase's condition being false at that level, the phase changes) go in one addition. Returns how many samples ran
    // up to the one after which the envelope is Stopped (n if it isn't): the voice dies after that sample
    unsigned runMany(unsigned n) {
        for (unsigned i = 0; i < n;) {
            if (phase == Stopped) return i + 1;   // that sample's run() does nothing, and the voice dies after it
            if (counter < 0x800000u && (phase == Sustain || !((!decrease && level >= target) || (decrease && level <= target)))) {
                const u32 c = counterStep();
                const u32 quiet = (0x800000u - counter - 1u) / c;   // samples before the one whose addition reaches the overflow
                if (quiet > 0) {
                    const u32 k = std::min<u32>(quiet, n - i);
                    counter += k * c;
                    i += k;
                    continue;
                }
            }
            run();
            ++i;
            if (phase == Stopped) return i;
        }
        return n;
    }
    void attack() { phase = Attack; level = 0; counter = 0; update(); }
    void release() { if (phase != Stopped) { phase = Release; counter = 0; update(); } }
    void stop() { phase = Stopped; level = 0; }
};

// ---------------------------------------------------------------- SPU2 ADPCM decoder

// Where a voice is in its samples. 16-byte blocks: (filter << 4 | shift), flags (1 = end, 2 = repeat, 4 = loop start), 14 bytes = 28
// 4-bit samples. The samples themselves are not part of it (the engine finds them: VoiceState::srcKind).
struct AdpcmPos {
    u32 size = 0, pos = 0, loop = 0;
    s32 h1 = 0, h2 = 0;
    u8 ended = 0;
    u8 honorFlags = 1;   // .VPK files mark neither end nor loop: they stop at the end of the data
    u8 pad[2] = {};

    // Decodes one block (28 samples). Returns false with nothing when it's finished. `avail` is how many bytes of the samples are in
    // (a stream's still download): a block past them decodes as a block of zeros (silence, and a history of zeros), so the position
    // moves on as if the samples were there
    bool block(const u8 *data, s16 out[28], u32 avail = ~0u) {
        static constexpr s32 k[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
        static constexpr u8 kSilentBlock[16] = {};
        if (ended || !data || pos > size || size - pos < 16) { ended = 1; return false; }   // no wrap: pos and size come from a snapshot too
        const u8 *b = pos + 16 <= avail ? data + pos : kSilentBlock;
        const int shift = b[0] & 15, filt = std::min(b[0] >> 4, 4), fl = honorFlags ? b[1] : 0;
        if (fl & 4) loop = pos;
        for (int i = 0; i < 28; ++i) {
            const int nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
            s32 s = s16(u16(nib << 12)) >> shift;
            s += (k[filt][0] * h1 + k[filt][1] * h2) >> 6;
            s = std::clamp<s32>(s, -32768, 32767);
            h2 = h1; h1 = s;
            out[i] = s16(s);
        }
        pos += 16;
        if (fl & 1) {
            if (fl & 2) pos = loop;
            else ended = 1;   // this block's 28 samples still play
        }
        return true;
    }
};

// A restored state (Engine::loadState) keeps only values the mixer can use: a snapshot may come from another player's machine (a
// drop-in), and these are positions, lengths and indexes. A voice reads within its samples (`dataBytes` of them), a sound's group is one
// of the 32 master volumes, and a block sound still playing has its next grain in its list
inline bool readerInRange(const AdpcmPos &a, size_t dataBytes) { return a.size <= dataBytes && a.pos <= a.size && a.loop <= a.size; }
inline bool groupInRange(int group) { return group >= 0 && group < 32; }
inline bool nextGrainInRange(bool done, int nextGrain, size_t grains) { return done || (nextGrain >= 0 && size_t(nextGrain) < grains); }

// The decoder's history before the block at `pos` of the samples at `data`: a stream voice records one per block it decodes, in a ring
// of kHistoryBlocks on this PC (not game state), so a restore can take the decode up again at a recent position
struct BlockHistory {
    u32 pos = 0;
    const u8 *data = nullptr;
    s32 h1 = 0, h2 = 0;
};
constexpr u32 kHistoryBlocks = 1024;   // 1024 blocks: 16 KiB of samples, about half a second of 44.1 kHz stream (a rollback goes back a few frames)

// One SPU2 voice: ADPCM -> resampling by pitch -> envelope -> left/right volume. Plain data: no pointers (srcKind and srcId say where
// the samples are), no padding, so a voice compares and hashes by its bytes.
struct VoiceState {
    AdpcmPos src;
    Adsr adsr;
    std::array<s16, 64> fifo{};
    s32 head = 0, count = 0;
    u32 counter = 0;
    u16 pitch = 0x1000;
    u8 used = 0;
    u8 srcKind = 0;           // 0 none (the samples are gone), 1 a bank's sample block (srcId: the bank's handle), 2 a stream channel's blob (srcId: sound * 2 + channel)
    u8 paused = 0;
    u8 envelope = 1;          // streams: no ADSR
    u8 dead = 0;
    u8 channel = 0;
    u8 silenced = 0;          // the game killed it (it is in its release with its volume at zero)
    u8 pad[3] = {};
    u32 srcId = 0;
    Tone tone{};
    s32 gVol = 0, gPan = 0;

    s16 peek(int i) const { return fifo[size_t((head + i) & 63)]; }
    // `avail`: how many bytes of the samples are in (AdpcmPos::block); `hist`: the ring that records the history before each block, or null
    void refill(const u8 *data, u32 avail = ~0u, BlockHistory *hist = nullptr) {
        while (count < 8 && !src.ended) {
            s16 b[28];
            const BlockHistory before{src.pos, data, src.h1, src.h2};
            if (!src.block(data, b, avail)) break;
            if (hist) hist[(before.pos / 16) & (kHistoryBlocks - 1)] = before;
            for (s16 s : b) { fifo[size_t((head + count) & 63)] = s; ++count; }
        }
    }
    void keyOn(const u8 *data, u32 avail = ~0u, BlockHistory *hist = nullptr) { adsr.attack(); counter = 0; head = count = 0; dead = 0; refill(data, avail, hist); }
    void keyOff() { if (envelope) adsr.release(); else dead = 1; }

    // One output sample at 48 kHz (accumulates into l/r). kHeard false: the voice advances exactly as it would (samples taken in, pitch
    // counter, envelope, end), but its sample is not computed: a frame no one hears
    template <bool kHeard = true>
    void run(s32 &l, s32 &r, const u8 *data, u32 avail, BlockHistory *hist, s32 volL, s32 volR) {
        if (dead || paused) return;
        refill(data, avail, hist);
        if (count < 4) {
            if (src.ended) { dead = 1; return; }
        }
        s32 s = 0;
        if constexpr (kHeard) {
            // cubic interpolation (Catmull-Rom) between peek(1) and peek(2); the SPU2 uses a 4-point Gaussian
            const float t = float(counter) / 4096.0f;
            const float p0 = peek(0), p1 = peek(1), p2 = peek(2), p3 = peek(3);
            float v = p1 + 0.5f * t * (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3 + t * (3 * (p1 - p2) + p3 - p0)));
            s = s32(std::clamp(v, -32768.0f, 32767.0f));
        }
        counter += std::min<u32>(pitch, 0x3fff);
        int steps = int(counter >> 12);
        counter &= 0xfff;
        while (steps-- > 0 && count > 0) { head = (head + 1) & 63; --count; }
        if (envelope) {
            if constexpr (kHeard) s = (s * adsr.level) >> 15;
            adsr.run();
            if (adsr.phase == Adsr::Stopped) dead = 1;
        }
        if constexpr (kHeard) {
            l += (s * volL) >> 15;
            r += (s * volR) >> 15;
        }
    }
};

// A voice's samples no one hears, `n` of them at once (the engine's unheard frames between two ticks): the same state as n calls of
// run<false>. Between the samples that decode a block or may end the voice (fewer than 8 samples left in the FIFO), the FIFO position
// and the pitch counter move in one step: with 8 or more samples in, a sample takes at most 4 (pitch < 0x4000) and none is clamped.
// The envelope jumps the same way (Adsr::runMany) and cuts the stretch at the sample it stops after.
inline void advanceUnheard(VoiceState &v, unsigned n, const u8 *data, u32 avail, BlockHistory *hist) {
    const u32 step = std::min<u32>(v.pitch, 0x3fff);
    s32 l = 0, r = 0;
    for (unsigned k = 0; k < n && !v.dead && !v.paused;) {
        if (v.count < 8 || v.counter > 0xfff) {   // this sample may decode a block or end the voice: one sample as run<false> does it
            v.run<false>(l, r, data, avail, hist, 0, 0);
            ++k;
            continue;
        }
        // samples j = 0, 1, ... start with count - ((counter + j * step) >> 12) samples in; the stretch is the ones with 8 or more
        unsigned m = n - k;
        if (step > 0) {
            const u32 room = (u32(v.count - 7) << 12) - v.counter;   // the stretch ends at the first j with j * step >= room
            m = unsigned(std::min<u32>(m, (room + step - 1) / step));
        }
        if (v.envelope) {
            const unsigned ran = v.adsr.runMany(m);
            if (ran < m || v.adsr.phase == Adsr::Stopped) {
                m = ran;
                v.dead = 1;
            }
        }
        const u32 total = v.counter + u32(m) * step;
        const s32 taken = s32(total >> 12);
        v.counter = total & 0xfff;
        v.head = (v.head + taken) & 63;
        v.count -= taken;
        k += m;
    }
}

struct Lfo {
    enum Type { Off, Sine, Square, Triangle, Saw, Rand };
    enum Target { None, Volume, Pan, PMod, PBend };
    int type = Off, target = None;
    u16 setupFlags = 0;   // the grain's low byte; 16 bits leave no padding before depth
    s16 depth = 0;
    s32 nextStep = 0, stepSize = 0, hold1 = 0, hold2 = 0, range = 0;
    u32 tick = 0;
    s32 get(s32 mult);
};

// ---------------------------------------------------------------- sounds: what the engine keeps of each

// A playing sound: a bank sound running its grains (kind 1, with the child sounds it started) or a .VPK/.VAG stream (kind 2). Voices
// are indexes into EngineState::voices; a bank sound's `voice` list is in the order they were started.
struct SoundState {
    u8 kind = 0;   // 0 free
    u8 paused = 0, done = 0, skipGrains = 0;
    u32 handle = 0;   // what the game holds; 0 for a child sound
    s32 group = 0;
    u32 bankHandle = 0, sfxIndex = 0;
    s32 origVol = 0, origPan = 0, curVol = 0, curPan = 0, curPb = 0, curPm = 0;
    s32 appVol = 0, appPan = 0, appPb = 0, appPm = 0;
    s32 lfoVol = 0, lfoPan = 0, lfoPm = 0, lfoPb = 0;
    s32 note = 60, fine = 0;
    std::array<s8, 4> regs{};
    std::array<Lfo, 4> lfo{};
    s32 nextGrain = 0, countdown = 0, grainsToPlay = 0, grainsToSkip = 0;
    s32 vol = 0x400, pan = 0;   // a stream's
    s16 parent = -1;
    u8 nChildren = 0, nVoices = 0;
    std::array<s16, kMaxChildren> child{};
    std::array<u16, kMaxSoundVoices> voice{};
    u8 nch = 0;   // a stream's channels (voice[c], chVol[c], chPan[c])
    u8 pad[3] = {};
    std::array<s32, 2> chVol{}, chPan{};
};

// All of the engine's state, as one block of bytes: what a rollback snapshot saves and restores (the game polls the engine: whether a
// sound still plays, the tick count, and the handles it hands out all follow from this). Fixed-size tables, no pointers, no padding.
// Free table slots are all zero, so equal states are equal bytes.
struct EngineState {
    u32 nextHandle = 0, nextBank = 1, tick = 0, rng = 0x989u;
    s32 tickPhase = 0;
    u32 mono = 0;   // snd_SetPlaybackMode
    std::array<s32, 32> master{};
    std::array<s8, 32> blockReg{};   // global grain registers (negative)
    std::array<u32, kGameBanks> bankHandle{};   // the game's banks loaded now (0: slot free)
    std::array<std::array<s16, kMaxCycle>, kBankSlots> cycle{};   // each bank's RAND_PLAY and PLAY_CYCLE grains' last choice
    u32 nRoots = 0;
    std::array<u16, kMaxSounds> root{};   // the sounds the game holds, in the order it started them
    std::array<VoiceState, kMaxVoices> voices{};
    std::array<SoundState, kMaxSounds> sounds{};
};
static_assert(std::is_trivially_copyable_v<EngineState> && std::has_unique_object_representations_v<EngineState>,
              "the engine's state must be plain data with no padding");

class Engine;

// ---------------------------------------------------------------- Engine

class Engine {
public:
    using Reader = std::function<bool(u32 lsn, u32 sectors, u8 *dst)>;

    static Engine &get() { static Engine e; return e; }

    void setReader(Reader r) { std::lock_guard<std::mutex> g(m_); reader_ = std::move(r); }

    // How the game waits for a read of its sound data that failed: whether the read can go through on this PC at all (the whole span of
    // sectors is there: one that can't fails at once, the same on every PC), whether the game is stopping or its match is over, and
    // `waiting`, told when a wait starts (true) and ends (false): the game is stopped on purpose meanwhile
    struct GameWait {
        std::function<bool(u32 lsn, u32 sectors)> readable;
        std::function<bool()> stopping;
        std::function<void(bool)> waiting;
    };

    // A read of the game's own sound data (a stream's header, a bank). Its result decides handles and lengths the game reads back, so
    // with `wait` a read that fails, and that wait->readable says can go through here, is tried again, with a back-off, until it goes
    // through (#642), as the game's own disc reads are: a fight waits on this PC rather than go on differently from the others'. The
    // wait ends without the read when wait->stopping says so or the reader is taken away, checked through the back-off and once more
    // before the next try; the reader is the one set at each try. Without `wait` (a spectator's Follower, tools): one try
    bool readForGame(u32 lsn, u32 sectors, u8 *dst, const GameWait *wait, const char *what) {
        auto current = [this] { std::lock_guard<std::mutex> g(m_); return reader_; };
        struct Waiting {   // from the first failed try to the end, however it ends
            const GameWait *w = nullptr;
            void start(const GameWait *g) { if (!w && g->waiting) (w = g)->waiting(true); }
            ~Waiting() { if (w) w->waiting(false); }
        } waiting;
        for (u32 tries = 1;; ++tries) {
            const Reader rd = current();
            if (!rd) return log("[snd] %s at LSN %u: no disc reader\n", what, lsn), false;
            if (rd(lsn, sectors, dst)) return true;
            if (!wait || (tries == 1 && !wait->readable(lsn, sectors))) return log("[snd] %s at LSN %u: read failed\n", what, lsn), false;
            waiting.start(wait);
            if (tries == 1 || tries % 10 == 0) log("[snd] %s at LSN %u: read failed (%u tries), trying again\n", what, lsn, tries);
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::min<u32>(100u * tries, kGameReadRetryMaxMs));
            for (;;) {
                if (wait->stopping() || !current()) return log("[snd] %s at LSN %u: the game stopped waiting for it\n", what, lsn), false;
                if (std::chrono::steady_clock::now() >= until) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(kGameReadPollMs));
            }
        }
    }

    // Bank by starting sector (snd_BankLoadByLoc). 0 on error. A bank the game unloaded a moment ago comes back from memory (the same
    // handle again is what a rollback's redone frame asks for). `wait`: see readForGame
    u32 loadBank(u32 lsn, u32 offset, const GameWait *wait = nullptr) {
        {
            std::lock_guard<std::mutex> g(m_);
            if (offset == 0)
                if (auto kept = takeRetired(kGameBankBase + st_.nextBank, lsn)) return addGameBank(std::move(kept), lsn);
        }
        if (offset != 0) return log("[snd] bank at LSN %u: offset %u is not read\n", lsn, offset), 0u;
        std::vector<u8> head(2048);
        if (!readForGame(lsn, 1, head.data(), wait, "bank")) return 0u;
        const u32 n = rd32(head.data() + 4);
        if (n < 2 || n > 8) return log("[snd] LSN %u is not a bank\n", lsn), 0u;
        uint64_t total = 0;   // the end of the bank's last part
        for (u32 i = 0; i < n; ++i) total = std::max<uint64_t>(total, uint64_t(rd32(head.data() + 8 + 8 * i)) + rd32(head.data() + 12 + 8 * i));
        if (total == 0 || total > kMaxBankBytes) return log("[snd] bank at LSN %u: %llu bytes is no bank\n", lsn, (unsigned long long)total), 0u;
        std::vector<u8> file(size_t((total + 2047) / 2048 * 2048));
        if (!readForGame(lsn, u32(file.size() / 2048), file.data(), wait, "bank")) return 0u;
        std::lock_guard<std::mutex> g(m_);
        return addGameBank(std::shared_ptr<Bank>(Bank::parse(file.data(), file.size())), lsn);
    }
    // A bank of the port's own (not one of the game's: its handle is outside the game's counter and snapshots leave it loaded).
    // forceGroup >= 0: every sound in the bank plays in this group (master volume and pause are per group), not the one the bank says
    u32 loadBankData(const std::vector<u8> &file, int forceGroup = -1) {
        std::shared_ptr<Bank> b(Bank::parse(file.data(), file.size()));
        if (b && forceGroup >= 0)
            for (Sfx &s : b->sounds) s.group = s8(forceGroup);
        std::lock_guard<std::mutex> g(m_);
        return addHostBank(std::move(b));
    }
    // A custom monster's own bank: loaded by the port and kept like its own banks (outside the game's 32, so it never takes a game bank's
    // handle and a restore leaves it loaded), but the game plays it, so its sounds are the game's: snapshot, handles, random numbers. It
    // takes the first free of the kModBanks slots and handle kModBankBase + that slot: the same handles on every PC that loads the same
    // banks in the same order, whatever else the port loaded first. 0 when the bank is invalid or the slots are full.
    u32 loadModBank(const std::vector<u8> &file) {
        std::shared_ptr<Bank> b(Bank::parse(file.data(), file.size()));
        if (!b) return log("[snd] invalid bank (mod)\n"), 0u;
        std::lock_guard<std::mutex> g(m_);
        for (int n = 0; n < kModBanks; ++n) {
            const int slot = kGameBanks + kPortBanks + n;
            if (slots_[size_t(slot)].handle) continue;
            const u32 h = kModBankBase + u32(n);
            log("[snd] bank %s loaded (mod): %zu sounds, %zu bytes of samples -> %#x\n", b->id.c_str(), b->sounds.size(), b->samples.size(), h);
            initCycle(slot, *b);
            slots_[size_t(slot)] = {h, 0, std::move(b), true};
            return h;
        }
        return log("[snd] bank (mod): table full\n"), 0u;
    }
    void unloadBank(u32 h) {
        std::lock_guard<std::mutex> g(m_);
        const int slot = slotOf(h);
        if (slot < 0) return;
        destroyRootsWhere([&](const SoundState &s) { return s.kind == 1 && s.bankHandle == h; });
        if (slot < kGameBanks && frameLocked_) {   // a rollback can go back to before this
            retired_.push_back({h, slots_[size_t(slot)].lsn, frames_, std::move(slots_[size_t(slot)].bank)});
            while (retired_.size() > 16) retired_.erase(retired_.begin());
        }
        slots_[size_t(slot)] = {};
        if (slot < kGameBanks) st_.bankHandle[size_t(slot)] = 0;
        st_.cycle[size_t(slot)].fill(0);
    }
    const Bank *bank(u32 h) const { const int slot = slotOf(h); return slot < 0 ? nullptr : slots_[size_t(slot)].bank.get(); }
    // The game bank loaded from sector `lsn` (0: none), and a game bank's sector (0: no such bank): a thin spectator plays the server
    // copy's sounds by bank sector, since its own handles differ (wotm_soundstream.hpp)
    u32 bankByLsn(u32 lsn) const {
        std::lock_guard<std::mutex> g(m_);
        for (int i = 0; i < kGameBanks; ++i)
            if (slots_[size_t(i)].handle && slots_[size_t(i)].lsn == lsn) return slots_[size_t(i)].handle;
        return 0;
    }
    u32 bankLsn(u32 h) const {
        std::lock_guard<std::mutex> g(m_);
        const int slot = slotOf(h);
        return slot >= 0 && slot < kGameBanks ? slots_[size_t(slot)].lsn : 0;
    }

    // snd_PlaySoundVolPanPMPB: vol 0..0x400 (0x400 = the bank's volume), pan in degrees (-1 = the bank's), pm/pb = pitch mod/bend. 0 when
    // the sound can't start (no such sound, or the engine's tables are full)
    u32 play(u32 bankHandle, int sound, s32 vol, s32 pan, s32 pm, s32 pb) {
        std::lock_guard<std::mutex> g(m_);
        if (slotOf(bankHandle) < 0) return 0;
        const int s = newBlock(bankHandle, sound, -1, -1, vol, pan, pm, pb, nullptr);
        if (s < 0) return 0;
        const bool port = portBank(bankHandle);
        const u32 h = port ? kHostBankBase + ++hostHandle_ : newHandle();   // the game's count is not the port's to use
        st_.sounds[size_t(s)].handle = h;
        if (port) hostRoot_[nHostRoots_++] = u16(s);
        else st_.root[st_.nRoots++] = u16(s);
        return h;
    }
    // snd_PlayVAGStreamByLoc: the stream starts from its header sector alone; its samples load on the engine's loader thread while it
    // plays (silence until they are in: on the browser they are still downloading), so a stage is on screen before its music arrived.
    // The handle, the position and when the sound ends never depend on the load: they are the same on every player's PC. The header
    // read gives the stream's length and whether it starts at all (`wait`: see readForGame)
    u32 playStream(u32 lsn, s32 vol, s32 pan, int group, const GameWait *wait = nullptr) {
        std::vector<u8> head(2048);
        const auto readStart = std::chrono::steady_clock::now();
        if (!readForGame(lsn, 1, head.data(), wait, "stream")) return 0u;
        // a header that came at once is in the page's cache (or on a disk): the rest of the stream is too, and nothing is gained by waiting
        const bool readAtOnce = std::chrono::steady_clock::now() - readStart < std::chrono::milliseconds(kAtOnceMs);
        StreamHeader hd;
        if (!parseStreamHeader(head.data(), hd)) return log("[snd] LSN %u is not .VPK/.VAG\n", lsn), 0u;
        std::lock_guard<std::mutex> g(m_);
        if (!reader_) return log("[snd] stream at LSN %u: no disc reader\n", lsn), 0u;
        std::shared_ptr<StreamLoad> load;
        const StreamName place{lsn, hd.start, hd.perCh, hd.inter, hd.nch};
        for (const auto &l : loads_)   // a stream started again while it loads (a frame run again by a rollback) shares the samples being loaded
            if (samePlace(l->place(), place)) { load = l; break; }   // the newest
        if (load) unpark(load);
        if (!load) {
            load = std::make_shared<StreamLoad>();
            load->lsn = lsn; load->start = hd.start; load->perCh = hd.perCh; load->inter = hd.inter; load->nch = hd.nch;
            load->read = reader_;
            load->music = size_t(hd.perCh) * hd.nch >= kMusicBytes;
            if (!readAtOnce && load->music) {
                load->stageSeq = stageSeq_.load() + 1;
                if (frameLocked_) { if (musicLoadFrames_) load->startFrame = frames_ + musicLoadFrames_; }
                else if (musicLoadDelayMs_) load->notBefore = std::chrono::steady_clock::now() + std::chrono::milliseconds(musicLoadDelayMs_);
            }
            for (u32 c = 0; c < hd.nch; ++c) load->bytes[c] = std::make_shared<std::vector<u8>>(hd.perCh, u8(0));
            makeRoom();
            loads_.insert(loads_.begin(), load);
            {
                std::lock_guard<std::mutex> lg(loadM_);
                loadQueue_.push_back(load);
                if (!loadThread_.joinable()) loadThread_ = std::thread([this] { loaderMain(); });
            }
            loadCv_.notify_all();
        }
        StreamData sd;
        sd.channels = hd.nch; sd.rate = hd.rate; sd.vol = hd.vol; sd.pan = hd.pan;
        sd.name = {lsn, load->start, load->perCh, load->inter, load->nch};
        for (u32 c = 0; c < hd.nch; ++c) sd.data[c] = load->bytes[c];
        return startStream(sd, vol, pan, group);
    }
    // How long after it starts a piece of music waits before it is read: `frames` game frames when frame locked, `ms` when not (0: not at all)
    void setMusicLoadDelay(u32 frames, u32 ms) { musicLoadFrames_ = frames; musicLoadDelayMs_ = ms; }
    // The native layer calls it when a stage is first drawn: music that started before then (the stage's own) loads now, whatever its delay
    void stageOnScreen() { stageSeq_.fetch_add(1); loadCv_.notify_all(); }
    // While held, music (kMusicBytes or more) loads only for waitStreams: a joiner that watches the stream first keeps the line for it. Only
    // the samples wait; the stream plays on, silent, in step with everyone's. Released, the music that waited loads paced (loaderMain), so
    // it does not fill the line again at once, and without the stage or frames it would otherwise wait for: it already waited, and a page
    // that stays on the copy's stream never draws the stage. Music no sound plays any more (a round that ended while it was held) leaves
    // the queue unread until a sound plays it again (unpark). Returns how many music loads wait in the queue
    size_t holdMusic(bool on) {
        size_t held = 0;
        {
            std::lock_guard<std::mutex> g(m_);
            std::lock_guard<std::mutex> lk(loadM_);
            if (!on && !musicHeld_) return 0;   // nothing held: a release changes nothing
            musicHeld_ = on;
            for (auto it = loadQueue_.begin(); it != loadQueue_.end();) {
                const std::shared_ptr<StreamLoad> &s = *it;
                if (s->music && !on) {
                    s->paced = true; s->stageSeq = 0; s->startFrame = 0; s->notBefore = {};
                    if (!played(*s)) {
                        log("[snd] stream at LSN %u: no sound plays it at its release, not read until one does\n", s->lsn);
                        s->parked = true;
                        it = loadQueue_.erase(it);
                        continue;
                    }
                }
                if (s->music) ++held;
                ++it;
            }
        }
        loadCv_.notify_all();
        return held;
    }
    // Waits until every stream's samples are in (tests and the tools that record a stream to a file)
    void waitStreams() {
        std::unique_lock<std::mutex> lk(loadM_);
        loadNow_ = true;   // no frames run while a tool waits
        loadCv_.notify_all();
        loadCv_.wait(lk, [&] { return loadQueue_.empty() && !loadBusy_; });
        loadNow_ = false;
    }
    // Whether every stream's samples are in, without waiting (a thread that must not block, such as the browser's main thread)
    bool streamsLoaded() {
        std::lock_guard<std::mutex> lk(loadM_);
        return loadQueue_.empty() && !loadBusy_;
    }

    void stop(u32 h) { std::lock_guard<std::mutex> g(m_); if (const int s = find(h); s >= 0) soundStop(s); }
    void pause(u32 h, bool p) { std::lock_guard<std::mutex> g(m_); if (const int s = find(h); s >= 0) soundSetPause(s, p); }
    bool playing(u32 h) { std::lock_guard<std::mutex> g(m_); return find(h) >= 0; }
    bool paused(u32 h) const { std::lock_guard<std::mutex> g(m_); const int s = find(h); return s >= 0 && st_.sounds[size_t(s)].paused; }
    void setVolPan(u32 h, s32 vol, s32 pan) { std::lock_guard<std::mutex> g(m_); if (const int s = find(h); s >= 0) soundSetVolPan(s, vol, pan); }
    void setPMod(u32 h, s32 pm) { std::lock_guard<std::mutex> g(m_); if (const int s = find(h); s >= 0) soundSetPMod(s, pm); }
    void setPBend(u32 h, s32 pb) { std::lock_guard<std::mutex> g(m_); if (const int s = find(h); s >= 0) soundSetPBend(s, pb); }
    // snd_SetSoundParams: mask 1 = volume, 4 = pan, 8 = pitch mod, 0x10 = pitch bend (deduced from the game's calls)
    void setParams(u32 h, u32 mask, s32 vol, s32 pan, s32 pm, s32 pb) {
        std::lock_guard<std::mutex> g(m_);
        const int s = find(h);
        if (s < 0) return;
        if (mask & 5) soundSetVolPan(s, (mask & 1) ? vol : kVolumeDontChange, (mask & 4) ? pan : kPanDontChange);
        if (mask & 8) soundSetPMod(s, pm);
        if (mask & 0x10) soundSetPBend(s, pb);
    }
    void stopAll() { std::lock_guard<std::mutex> g(m_); destroyRootsWhere([](const SoundState &) { return true; }); }
    void stopAllStreams() { std::lock_guard<std::mutex> g(m_); destroyRootsWhere([](const SoundState &s) { return s.kind == 2; }); }
    void pauseGroups(u32 mask, bool p) {
        std::lock_guard<std::mutex> g(m_);
        eachRoot([&](int s) {
            if (st_.sounds[size_t(s)].group < 32 && (mask >> st_.sounds[size_t(s)].group) & 1) soundSetPause(s, p);
        });
    }
    void setMasterVolume(int group, s32 vol) {
        std::lock_guard<std::mutex> g(m_);
        if (group < 0 || group >= 32) return;
        st_.master[size_t(group)] = std::clamp<s32>(vol, 0, 0x400);
        eachRoot([&](int s) { if (st_.sounds[size_t(s)].group == group) soundRefreshVolume(s); });
    }
    s32 masterVolume(int group) const { std::lock_guard<std::mutex> g(m_); return group >= 0 && group < 32 ? st_.master[size_t(group)] : 0; }
    // This PC's volume, 0..100 %, on top of the game's master volume (AUDIO tab, WOTM_VOL_SFX / WOTM_VOL_MUSIC). The game never sees it
    // (masterVolume stays the game's own), so it changes what you hear, not the game. `kind` 0 is the effects, 1 the music. The game
    // plays its music in group 1 and spreads its effects over the others (voices, ambient, the pause menu, the announcer), so
    // playerVolume(group) gives the music's percent for group 1 and the effects' for every other group.
    static int volumeKind(int group) { return group == 1 ? 1 : 0; }
    void setPlayerVolume(int kind, int percent) {
        if (kind < 0 || kind >= 2) return;
        percent = std::clamp(percent, 0, 100);
        if (player_[size_t(kind)].exchange(percent) == percent) return;
        std::lock_guard<std::mutex> g(m_);
        eachRoot([&](int s) { if (volumeKind(st_.sounds[size_t(s)].group) == kind) soundRefreshVolume(s); });
    }
    int playerVolume(int group) const { return player_[size_t(volumeKind(group))].load(); }
    void setMono(bool m) { std::lock_guard<std::mutex> g(m_); st_.mono = m; }
    s32 sramFree() const {   // the SPU2's 2 MB minus what's "loaded" (informational only; the game prints it)
        size_t used = 0;
        for (int i = 0; i < kGameBanks; ++i)   // the game reads this: the port's own banks are not in it
            if (slots_[size_t(i)].bank) used += slots_[size_t(i)].bank->samples.size();
        return s32(std::max<long long>(0, 0x1f0000ll - static_cast<long long>(used)));
    }

    // Mixing: stereo s16 frames at 48 kHz (audio thread). With sound locked to the frame (setFrameLocked, the netcode's deterministic mode)
    // the audio thread only drains what advanceFrame has already mixed; when each sound ends (playing(), which the game queries) then depends only
    // on the game's frames, never on the audio device's pace.
    void mix(s16 *out, unsigned frames) {
        if (frameLocked_) {
            std::lock_guard<std::mutex> g(ringM_);
            for (unsigned i = 0; i < frames; ++i) {
                const bool have = !ring_.empty();
                out[2 * i] = have ? ring_.front()[0] : 0;
                out[2 * i + 1] = have ? ring_.front()[1] : 0;
                if (have) ring_.pop_front();
            }
            return;
        }
        render(out, frames);
    }
    void setFrameLocked(bool on) { frameLocked_ = on; }
    bool frameLocked() const { return frameLocked_; }
    // Mix a frame no one hears all the same (true) or only advance its state (false, the default). The same state either way; the
    // switch is for timing one against the other (WOTM_SIMAB=snd). Game thread only
    void setMixUnheard(bool on) { mixUnheard_ = on; }
    // Advance an unheard frame's voices one sample at a time (true) or in stretches (false, the default; advanceUnheard). The same
    // state either way; the switch is for timing one against the other (WOTM_SIMAB=sndstep). Game thread only
    void setUnheardBySample(bool on) { unheardBySample_ = on; }
    // One game frame with `fields` fields: mixes 800 frames per field (48000 / 60) on the game thread and queues them for the audio thread
    // (at most ~0.25 s queued: if the device stops, the oldest is dropped). `queue` false: the state advances, nothing is heard (a frame
    // run again by a rollback was heard the first time)
    void advanceFrame(unsigned fields, bool queue = true) {
        if (!frameLocked_) return;
        {
            std::lock_guard<std::mutex> g(m_);
            if (queue) framesRun_.store(++frames_, std::memory_order_relaxed);   // frames a rollback runs again are not new
            retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [&](const Retired &r) { return frames_ - r.frame > kRetireFrames; }),
                           retired_.end());
        }
        if (!queue && !mixUnheard_) {   // no one hears it: the state advances, no samples are computed
            advanceUnheard(800u * fields);
            return;
        }
        std::vector<s16> &buf = frameBuf_;
        buf.resize(size_t(2) * 800u * fields);
        render(buf.data(), 800u * fields);
        if (!queue) return;
        if (sink_ && sinkFailed_ && sinkFailed_()) useFallback();
        if (sink_) { sink_(buf.data(), buf.size() / 2); return; }
        std::lock_guard<std::mutex> g(ringM_);
        for (size_t i = 0; i < buf.size(); i += 2) ring_.push_back({buf[i], buf[i + 1]});
        while (ring_.size() > size_t(kRate / 4)) ring_.pop_front();
    }

    bool startOutput();         // the browser's worklet where there is one, else raylib's
    bool startRaylibOutput();   // raylib AudioStream (needs InitAudioDevice first)
    // An output the game thread feeds (the browser's AudioWorklet, native/wotm_snd_web.hpp): frames mixed by advanceFrame (a locked
    // engine) or pumpOutput go to `push`, and `queued` says how many it still holds
    // `failed` says the sink can't play (the browser's worklet did not start): the engine then goes to `fallback`, another output
    void setSink(std::function<void(const s16 *, size_t)> push, std::function<size_t()> queued, std::function<bool()> failed, std::function<void()> fallback) {
        sink_ = std::move(push); sinkQueued_ = std::move(queued); sinkFailed_ = std::move(failed); fallback_ = std::move(fallback);
    }
    bool hasSink() const { return bool(sink_); }
    // An engine that is not locked to the game frame mixes for its sink on a thread of its own (the sound's time and what the sink holds
    // then do not depend on how often the game thread gets round to a frame; offline there is nothing deterministic to protect). The
    // thread calls pumpOutput every few milliseconds.
    void startOutputThread(size_t targetFrames) {
        stopOutputThread();
        pumpRun_ = true;
        pumpThread_ = std::thread([this, targetFrames] {
            while (pumpRun_ && sink_) {   // the sink goes when it fails: the fallback plays, nothing is left to feed
                pumpOutput(targetFrames);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            pumpRun_ = false;
        });
    }
    bool outputThreadRunning() const { return pumpRun_; }
    void stopOutputThread() {
        pumpRun_ = false;
        if (pumpThread_.joinable()) pumpThread_.join();
    }
    // pumpOutput: mixes for the sink, on whichever thread calls it: the time that
    // went by since the last call (so the sounds' time goes on whether or not the sink plays: a suspended audio context does not freeze
    // the game's sounds) and, when the sink holds less than `targetFrames`, enough to be that far ahead of it
    void pumpOutput(size_t targetFrames) {
        if (!sink_ || frameLocked_) return;
        if (sinkFailed_ && sinkFailed_()) { useFallback(); return; }
        const auto now = std::chrono::steady_clock::now();
        const size_t due = pumped_ ? size_t(std::min<double>(std::chrono::duration<double>(now - lastPump_).count() * kRate, 4800)) : 0;
        pumped_ = true;
        lastPump_ = now;
        const size_t queued = sinkQueued_();
        size_t n = std::max(due, queued < targetFrames ? targetFrames - queued : 0);
        frameBuf_.resize(2 * 400);
        for (n = std::min<size_t>(n, 4800); n > 0;) {
            const size_t chunk = std::min<size_t>(n, 400);
            render(frameBuf_.data(), unsigned(chunk));
            sink_(frameBuf_.data(), chunk);
            n -= chunk;
        }
    }

    // Rollback (wotm_rollback.hpp): in a deterministic match the engine is game state (the game polls playing() and the tick count,
    // and both follow from the sounds, voices and random draws). The piece is EngineState's bytes plus the streams' samples, which are
    // shared, not copied. The banks are not in it: a snapshot names the game's banks it had loaded, and a restore brings back the ones the
    // game unloaded since (the engine keeps them for kRetireFrames frames); a snapshot older than that is refused.
    rollback::Piece rollbackPiece() {
        return {"sound engine", [this](rollback::Writer &w) { std::lock_guard<std::mutex> g(m_); saveState(w); },
                [this](rollback::Reader &r) { std::lock_guard<std::mutex> g(m_); loadState(r); }};
    }
    u32 tickCount() const { std::lock_guard<std::mutex> g(m_); return st_.tick; }
    // Sounds and voices that found a full table since the engine started (the tables are sized with room to spare)
    u32 refused() const { return refused_; }
    u32 peakSounds() const { return peakSounds_; }
    u32 peakVoices() const { return peakVoices_; }

    // a line with no values is written as it is (not read as a format), one with values through printf's format
    static void log(const char *text) { std::fputs(text, stderr); }
    template <class A0, class... A> static void log(const char *fmt, A0 a0, A... a) { std::fprintf(stderr, fmt, a0, a...); }

private:
    struct BankSlot { u32 handle = 0; u32 lsn = 0; std::shared_ptr<Bank> bank; bool game = false; };   // game: a mod bank (loadModBank)
    struct Retired { u32 handle; u32 lsn; u32 frame; std::shared_ptr<Bank> bank; };
    // A stream as the file lays it out: each channel's samples (shared; a snapshot keeps the same blob) and the header's volumes and rate
    // Where a stream's samples are on the disc, as its header sector says (StreamHeader): what a load of them needs, so another PC can
    // load them from this alone (a drop-in's joiner: the state names a stream instead of carrying its samples). lsn 0: none
    struct StreamName {
        u32 lsn = 0, start = 0, perCh = 0, inter = 0, nch = 0;
    };
    // A load is a stream's only when all five values of its place are the same (a state from another player may name the same lsn and
    // sizes with another start or turn: that is other samples). The one test of it, wherever a load is looked up
    static bool samePlace(const StreamName &a, const StreamName &b) {
        return a.lsn == b.lsn && a.start == b.start && a.perCh == b.perCh && a.inter == b.inter && a.nch == b.nch;
    }
    struct StreamData {
        std::array<rollback::Blob, 2> data;
        std::array<s32, 2> vol{{127, 127}}, pan{{0, 0}};
        u32 channels = 0, rate = 0;
        StreamName name;
    };
    // What a stream's header sector says: `perCh` bytes of samples per channel, from byte `start` of the file, the channels taking turns
    // every `inter` bytes
    struct StreamHeader {
        u32 perCh = 0, start = 0, inter = 0, rate = 0, nch = 0;
        std::array<s32, 2> vol{{127, 127}}, pan{{0, 0}};
    };
    // A stream's samples on their way in: the loader thread fills `bytes` from the disc and publishes how far each channel is filled
    // (`filled`, contiguous from the start); a voice reads below that mark only. The last kStreamLoads stay here so that a stream started
    // again (a replayed frame, the next round) finds its samples
    struct StreamLoad {
        u32 lsn = 0, start = 0, perCh = 0, inter = 0, nch = 0;
        StreamName place() const { return {lsn, start, perCh, inter, nch}; }
        Reader read;
        std::array<std::shared_ptr<std::vector<u8>>, 2> bytes;
        std::array<std::atomic<u32>, 2> filled{};
        std::atomic<bool> done{false};
        u32 startFrame = 0;   // music, frame locked: the engine frame from which it loads
        std::chrono::steady_clock::time_point notBefore{};   // music, not frame locked: the time from which it loads whatever happens
        u32 stageSeq = 0;     // music: it loads once the stage on screen count (stageOnScreen) has reached this, 0: no such wait
        bool music = false;   // kMusicBytes or more: holdMusic holds it
        bool paced = false;   // held music, released: loads a run at a time, each download followed by a pause as long (loaderMain)
        bool parked = false;  // held music no sound played at its release: out of the queue until one plays it (unpark; under m_)
        std::chrono::steady_clock::time_point resumeAt{};   // paced: the end of its pause, before which other loads go first
        u32 nextSector = 0;   // where its fill goes on (0: not begun)
        size_t doneBytes = 0; // bytes of the data region dealt so far
        std::chrono::steady_clock::time_point begunAt{};
    };
    static constexpr size_t kStreamLoads = 4;
    // Music (a stream of 2 MB or more) on the page build is read once the stage is on screen: its downloads would otherwise be in the line
    // with the stage's own. Frame locked (online) that is kMusicLoadFrames game frames after it starts; not frame locked (single player, no
    // frame is counted) a delay from its start that the stage's last loads fit in. A desktop build reads at once, as does a voice, a short stream or music whose first read came at once (cached)
    static constexpr size_t kMusicBytes = 2u << 20;
    static constexpr size_t kMaxNamedLoadBytes = 128u << 20;   // the most the new loads of one restored state may read from the disc in all
    static constexpr int kAtOnceMs = 100;   // a stream's first read faster than this was not a download
    static constexpr u32 kGameReadRetryMaxMs = 1000;   // the longest wait between two tries of a read for the game (readForGame)
    static constexpr u32 kGameReadPollMs = 20;   // how often that wait checks whether the game stopped waiting
    static constexpr uint64_t kMaxBankBytes = 64u << 20;   // more than any bank's parts end at (the sound RAM is 2 MB): a header past it is broken
    static constexpr u32 kFadeSamples = 2400;   // 50 ms: the fade-in of music whose samples came late
    static constexpr u32 kMusicLoadFrames = 30;

    Engine() { st_.master.fill(0x400); }
    ~Engine() {
        stopOutputThread();
        {
            std::lock_guard<std::mutex> lg(loadM_);
            loadStop_ = true;
        }
        loadCv_.notify_all();
        if (loadThread_.joinable()) loadThread_.join();
    }
    void useFallback() {
        sink_ = nullptr; sinkQueued_ = nullptr; sinkFailed_ = nullptr;
        if (fallback_) { auto f = std::move(fallback_); fallback_ = nullptr; f(); }
    }

    // ---- banks
    int slotOf(u32 h) const {
        if (h >= kModBankBase) {
            if (h - kModBankBase >= u32(kModBanks)) return -1;
            const int slot = kGameBanks + kPortBanks + int(h - kModBankBase);
            return slots_[size_t(slot)].handle == h ? slot : -1;
        }
        if (h >= kHostBankBase) {
            const int slot = kGameBanks + int((h - kHostBankBase) % kPortBanks);
            return slots_[size_t(slot)].handle == h ? slot : -1;
        }
        if (h < kGameBankBase) return -1;
        const int home = int((h - kGameBankBase) % kGameBanks);   // where it goes unless a bank loaded long ago still holds that slot
        if (slots_[size_t(home)].handle == h) return home;
        for (int i = 0; i < kGameBanks; ++i)
            if (slots_[size_t(i)].handle == h) return i;
        return -1;
    }
    std::shared_ptr<Bank> takeRetired(u32 handle, u32 lsn) {
        for (auto it = retired_.begin(); it != retired_.end(); ++it)
            if (it->handle == handle && it->lsn == lsn) {
                auto b = std::move(it->bank);
                retired_.erase(it);
                return b;
            }
        return nullptr;
    }
    void initCycle(int slot, const Bank &b) {
        st_.cycle[size_t(slot)].fill(0);
        for (const Sfx &s : b.sounds)
            for (const Grain &g : s.grains)
                if (g.cycleSlot >= 0) st_.cycle[size_t(slot)][size_t(g.cycleSlot)] = g.param(2);
    }
    u32 addGameBank(std::shared_ptr<Bank> b, u32 lsn) {
        if (!b) return log("[snd] invalid bank (LSN %u)\n", lsn), 0u;
        int slot = int(st_.nextBank % kGameBanks);
        for (int tries = 0; tries < kGameBanks && slots_[size_t(slot)].handle; ++tries) slot = (slot + 1) % kGameBanks;
        if (slots_[size_t(slot)].handle) return log("[snd] bank at LSN %u: table full\n", lsn), 0u;
        const u32 h = kGameBankBase + st_.nextBank++;
        log("[snd] bank %s loaded (LSN %u): %zu sounds, %zu bytes of samples -> %#x\n", b->id.c_str(), lsn, b->sounds.size(),
            b->samples.size(), h);
        initCycle(slot, *b);
        slots_[size_t(slot)] = {h, lsn, std::move(b)};
        st_.bankHandle[size_t(slot)] = h;
        return h;
    }
    u32 addHostBank(std::shared_ptr<Bank> b) {
        if (!b) return log("[snd] invalid bank (host)\n"), 0u;
        for (int tries = 0; tries < kPortBanks; ++tries) {
            const int slot = kGameBanks + int(hostBanks_ % kPortBanks);
            const u32 h = kHostBankBase + hostBanks_++;
            if (slots_[size_t(slot)].handle) continue;
            log("[snd] bank %s loaded: %zu sounds, %zu bytes of samples -> %#x\n", b->id.c_str(), b->sounds.size(), b->samples.size(), h);
            initCycle(slot, *b);
            slots_[size_t(slot)] = {h, 0, std::move(b)};
            return h;
        }
        return log("[snd] bank (host): table full\n"), 0u;
    }
    const Bank &bankOf(const SoundState &s) const { return *slots_[size_t(slotOf(s.bankHandle))].bank; }
    const Sfx &sfxOf(const SoundState &s) const { return bankOf(s).sounds[s.sfxIndex]; }
    s16 &cycleOf(const SoundState &s, const Grain &g) {
        const int slot = slotOf(s.bankHandle);
        if (slot < 0 || g.cycleSlot < 0) return scratch_ = 0;
        return st_.cycle[size_t(slot)][size_t(g.cycleSlot)];
    }

    // ---- tables
    template <class F> void eachRoot(F f) {   // the game's sounds, then the port's own
        for (u32 i = 0; i < st_.nRoots; ++i) f(int(st_.root[i]));
        for (u32 i = 0; i < nHostRoots_; ++i) f(int(hostRoot_[i]));
    }
    int find(u32 h) const {
        for (u32 i = 0; i < st_.nRoots; ++i)
            if (st_.sounds[st_.root[i]].handle == h) return st_.root[i];
        for (u32 i = 0; i < nHostRoots_; ++i)
            if (st_.sounds[hostRoot_[i]].handle == h) return hostRoot_[i];
        return -1;
    }
    u32 newHandle() {
        do { st_.nextHandle = (st_.nextHandle + 1) & 0x7fffffff; } while (st_.nextHandle == 0 || find(st_.nextHandle) >= 0);
        return st_.nextHandle;
    }
    int allocSound() {
        for (int i = hostSound_ ? kMaxSounds - kHostSounds : 0; i < (hostSound_ ? kMaxSounds : kMaxSounds - kHostSounds); ++i)
            if (!st_.sounds[size_t(i)].kind) {
                st_.sounds[size_t(i)] = SoundState{};
                st_.sounds[size_t(i)].kind = 1;
                if (!hostSound_) peakSounds_ = std::max<u32>(peakSounds_, u32(i + 1));
                return i;
            }
        return refuse("sound");
    }
    int allocVoice() {
        for (int i = hostSound_ ? kMaxVoices - kHostVoices : 0; i < (hostSound_ ? kMaxVoices : kMaxVoices - kHostVoices); ++i)
            if (!st_.voices[size_t(i)].used) {
                st_.voices[size_t(i)] = VoiceState{};
                st_.voices[size_t(i)].used = 1;
                voiceData_[size_t(i)] = nullptr;
                volL_[size_t(i)] = volR_[size_t(i)] = 0;
                avail_[size_t(i)] = ~0u;
                hist_[size_t(i)].clear();
                voiceHigh_ = std::max(voiceHigh_, i + 1);
                if (!hostSound_) peakVoices_ = std::max<u32>(peakVoices_, u32(i + 1));
                return i;
            }
        return refuse("voice");
    }
    int refuse(const char *what) {
        if (!refused_++) log("[snd] the engine's table of %ss is full: this one is not started (counted, not logged again)\n", what);
        return -1;
    }
    void freeVoice(int i) {
        st_.voices[size_t(i)] = VoiceState{};
        voiceData_[size_t(i)] = nullptr;
        volL_[size_t(i)] = volR_[size_t(i)] = 0;
        hist_[size_t(i)].clear();
    }
    // How many bytes of a voice's samples are in: all of a bank's, what the loader has filled of a stream's (all of it once the load is
    // gone from loads_, or when the blob came whole with a snapshot)
    u32 availOf(const VoiceState &v) const {
        if (v.srcKind != 2 || v.srcId >= 2 * kMaxSounds || !streamData_[v.srcId]) return v.src.size;
        const std::vector<u8> *blob = streamData_[v.srcId].get();
        for (const auto &l : loads_)
            for (u32 c = 0; c < l->nch; ++c)
                if (l->bytes[c].get() == blob) return l->filled[c].load(std::memory_order_acquire);
        return u32(blob->size());
    }
    BlockHistory *histOf(int i) {
        if (st_.voices[size_t(i)].srcKind != 2) return nullptr;
        if (hist_[size_t(i)].empty()) hist_[size_t(i)].assign(kHistoryBlocks, BlockHistory{});
        return hist_[size_t(i)].data();
    }
    // Frees a sound and what it holds (its children, its voices); the list it was in is the caller's to fix
    void destroySound(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        for (int i = 0; i < ss.nChildren; ++i) destroySound(ss.child[size_t(i)]);
        const int nv = ss.kind == 2 ? ss.nch : ss.nVoices;
        for (int i = 0; i < nv; ++i) freeVoice(ss.voice[size_t(i)]);
        if (ss.kind == 2) streamData_[size_t(2 * s)] = streamData_[size_t(2 * s + 1)] = nullptr, streamName_[size_t(s)] = StreamName{};
        ss = SoundState{};
    }
    // Destroys the sounds of a list of roots (the game's or the port's) that `gone` says, keeping the order of the rest
    template <class Gone> void sweepRoots(u16 *list, u32 &n, Gone gone) {
        u32 kept = 0;
        for (u32 i = 0; i < n; ++i) {
            const int s = list[i];
            if (gone(s)) destroySound(s);
            else list[kept++] = u16(s);
        }
        for (u32 i = kept; i < n; ++i) list[i] = 0;
        n = kept;
    }
    template <class Pred> void destroyRootsWhere(Pred pred) {
        const auto gone = [&](int s) { return pred(st_.sounds[size_t(s)]); };
        sweepRoots(st_.root.data(), st_.nRoots, gone);
        sweepRoots(hostRoot_.data(), nHostRoots_, gone);
    }
    void tickAll() {
        ++st_.tick;
        const auto done = [&](int s) { return soundTick(s); };
        sweepRoots(st_.root.data(), st_.nRoots, done);
        sweepRoots(hostRoot_.data(), nHostRoots_, done);
    }

    // ---- mixing
    void render(s16 *out, unsigned frames) { renderFrames<true>(out, frames); }
    // `frames` output frames' worth of engine time with no samples computed (VoiceState::run<false>): the state they leave is render's.
    // Between two ticks (the only place voices start, stop or change) the voices don't touch each other, so each one runs through the
    // whole stretch in turn instead of all of them sample by sample
    void advanceUnheard(unsigned frames) { renderFrames<false>(nullptr, frames); }
    template <bool kHeard>
    void renderFrames(s16 *out, unsigned frames) {
        std::lock_guard<std::mutex> g(m_);
        for (int j = 0; j < voiceHigh_; ++j) {   // how far each stream's samples are in, read once per call
            const VoiceState &v = st_.voices[size_t(j)];
            if (!v.used) { noSamples_[size_t(j)] = false; fadeLeft_[size_t(j)] = 0; continue; }
            avail_[size_t(j)] = availOf(v);
            if (v.srcKind == 2) {
                const bool silent = !v.src.ended && v.src.pos + 16 > avail_[size_t(j)];
                if (noSamples_[size_t(j)] && !silent) fadeLeft_[size_t(j)] = u16(kFadeSamples);
                noSamples_[size_t(j)] = silent;
            }
        }
        if constexpr (!kHeard) {
            s32 l = 0, r = 0;
            for (unsigned i = 0; i < frames;) {
                if (st_.tickPhase == 0) tickAll();
                const unsigned n = std::min(frames - i, unsigned(kTickSamples - st_.tickPhase));
                for (int j = 0; j < voiceHigh_; ++j) {
                    VoiceState &v = st_.voices[size_t(j)];
                    if (!v.used) continue;
                    BlockHistory *hist = hist_[size_t(j)].empty() ? nullptr : hist_[size_t(j)].data();
                    if (unheardBySample_)
                        for (unsigned k = 0; k < n && !v.dead && !v.paused; ++k)
                            v.run<false>(l, r, voiceData_[size_t(j)], avail_[size_t(j)], hist, 0, 0);
                    else
                        wotm::snd::advanceUnheard(v, n, voiceData_[size_t(j)], avail_[size_t(j)], hist);
                }
                st_.tickPhase = int((unsigned(st_.tickPhase) + n) % unsigned(kTickSamples));
                i += n;
            }
            while (voiceHigh_ > 0 && !st_.voices[size_t(voiceHigh_ - 1)].used) --voiceHigh_;
            return;
        }
        for (unsigned i = 0; i < frames; ++i) {
            if (st_.tickPhase == 0) tickAll();
            st_.tickPhase = (st_.tickPhase + 1) % kTickSamples;
            s32 l = 0, r = 0;
            for (int j = 0; j < voiceHigh_; ++j)
                if (st_.voices[size_t(j)].used) {
                    s32 vl = volL_[size_t(j)], vr = volR_[size_t(j)];
                    if (const u16 left = fadeLeft_[size_t(j)]) {   // the first samples of late music rise from silence
                        const s32 gain = s32(kFadeSamples - left);
                        vl = s32(int64_t(vl) * gain / kFadeSamples);
                        vr = s32(int64_t(vr) * gain / kFadeSamples);
                        fadeLeft_[size_t(j)] = u16(left - 1);
                    }
                    st_.voices[size_t(j)].run<kHeard>(l, r, voiceData_[size_t(j)], avail_[size_t(j)],
                                                      hist_[size_t(j)].empty() ? nullptr : hist_[size_t(j)].data(), vl, vr);
                }
            if constexpr (kHeard) {
                out[2 * i] = s16(std::clamp(l, -32768, 32767));
                out[2 * i + 1] = s16(std::clamp(r, -32768, 32767));
            }
        }
        while (voiceHigh_ > 0 && !st_.voices[size_t(voiceHigh_ - 1)].used) --voiceHigh_;
    }

    // ---- volume
    u32 rnd() {
        u32 &r = hostSound_ ? hostRng_ : st_.rng;   // the port's own sounds draw from their own generator: the game's sounds never feel them
        r = r * 1103515245u + 12345u;
        return (r >> 16) & 0x7fff;
    }
    bool portBank(u32 h) const {
        if (h < kHostBankBase) return false;
        const int slot = slotOf(h);
        return slot < 0 || !slots_[size_t(slot)].game;
    }
    // Whether the sound being run plays a bank of the port's own
    struct HostScope {
        Engine &e;
        bool prev;
        HostScope(Engine &eng, u32 bankHandle) : e(eng), prev(eng.hostSound_) { eng.hostSound_ = eng.portBank(bankHandle); }
        ~HostScope() { e.hostSound_ = prev; }
    };
public:
    VolPair makeVolume(int vol1, int pan1, int vol2, int pan2, int vol3, int pan3) const {
        s32 vol = vol1 * 258;
        vol = vol * vol2 / 0x7f;
        vol = vol * vol3 / 0x7f;
        if (vol == 0) return {};
        if (st_.mono) return {s16(vol), s16(vol)};
        int p = (pan1 + pan2 + pan3) % 360;
        if (p < 0) p += 360;
        p = p >= 270 ? p - 270 : p + 90;
        const auto &t = panTable();
        if (p < 180) return {s16(t[size_t(p)].left * vol / 0x3fff), s16(t[size_t(p)].right * vol / 0x3fff)};
        return {s16(t[size_t(p - 180)].right * vol / 0x3fff), s16(t[size_t(p - 180)].left * vol / 0x3fff)};
    }
    s32 adjustToGroup(s32 v, int group) const {   // group master volume, with 989snd's quadratic curve
        if (group >= 15) return v * playerVolume(group) / 100;
        v = std::min(v, 0x7ffe);
        v = v * st_.master[size_t(group)] / 0x400;
        v = v * playerVolume(group) / 100;
        const int sign = v < 0 ? -1 : 1;
        return v * v / 0x7ffe * sign;
    }
private:

    // ---- sounds, either kind
    bool soundTick(int s) { return st_.sounds[size_t(s)].kind == 1 ? blockTick(s) : streamTick(s); }
    void soundStop(int s) { if (st_.sounds[size_t(s)].kind == 1) blockStop(s); else streamStop(s); }
    void soundSetPause(int s, bool p) { if (st_.sounds[size_t(s)].kind == 1) blockSetPause(s, p); else streamSetPause(s, p); }
    void soundSetVolPan(int s, s32 vol, s32 pan) { if (st_.sounds[size_t(s)].kind == 1) blockSetVolPan(s, vol, pan); else streamSetVolPan(s, vol, pan); }
    void soundSetPMod(int s, s32 m) { if (st_.sounds[size_t(s)].kind == 1) blockSetPMod(s, m); }
    void soundSetPBend(int s, s32 b) { if (st_.sounds[size_t(s)].kind == 1) blockSetPBend(s, b); }
    void soundRefreshVolume(int s) { if (st_.sounds[size_t(s)].kind == 1) blockRefreshVolume(s); else streamApplyVolume(s); }

    // ---- bank sounds: run the grains
    // A sound for sound `sound` of the bank, started with those parameters. Its slot, or -1 (no such sound, tables full)
    int newBlock(u32 bankHandle, int sound, s32 vol, s32 pan, s32 appVol, s32 appPan, s32 pm, s32 pb, const std::array<s8, 4> *regs) {
        HostScope host(*this, bankHandle);
        const int slot = slotOf(bankHandle);
        if (slot < 0 || sound < 0 || sound >= int(slots_[size_t(slot)].bank->sounds.size())) return -1;
        const int s = allocSound();
        if (s < 0) return -1;
        SoundState &ss = st_.sounds[size_t(s)];
        ss.bankHandle = bankHandle;
        ss.sfxIndex = u32(sound);
        ss.group = slots_[size_t(slot)].bank->sounds[size_t(sound)].group;
        if (regs) ss.regs = *regs;
        startBlock(s, vol, pan, appVol, appPan, pm, pb);
        return s;
    }
    void startBlock(int s, s32 sfxVol, s32 sfxPan, s32 vol, s32 pan, s32 pm, s32 pb) {
        SoundState &ss = st_.sounds[size_t(s)];
        const Sfx &sfx = sfxOf(ss);
        if (sfxVol == -1) sfxVol = sfx.vol;
        if (sfxPan == -1) sfxPan = sfx.pan;
        if (vol == kVolumeDontChange) vol = 1024;
        if (pan == kPanReset || pan == kPanDontChange) pan = sfxPan;
        ss.origVol = sfxVol; ss.origPan = sfxPan;
        ss.curVol = std::min((sfxVol * vol) >> 10, 127);
        ss.curPan = pan; ss.curPb = pb; ss.curPm = pm;
        ss.appVol = vol; ss.appPan = pan; ss.appPb = pb; ss.appPm = pm;
        if (sfx.grains.empty()) { ss.done = 1; return; }
        ss.countdown = sfx.grains[0].delay;
        while (ss.countdown <= 0 && !ss.done) doGrain(s);
    }
    void cleanVoices(SoundState &ss) {
        u8 kept = 0;
        for (int i = 0; i < ss.nVoices; ++i) {
            if (st_.voices[ss.voice[size_t(i)]].dead) freeVoice(ss.voice[size_t(i)]);
            else ss.voice[kept++] = ss.voice[size_t(i)];
        }
        for (int i = kept; i < ss.nVoices; ++i) ss.voice[size_t(i)] = 0;
        ss.nVoices = kept;
    }
    void eraseChild(SoundState &ss, int i) {
        destroySound(ss.child[size_t(i)]);
        for (int k = i; k + 1 < ss.nChildren; ++k) ss.child[size_t(k)] = ss.child[size_t(k + 1)];
        ss.child[size_t(--ss.nChildren)] = 0;
    }
    bool blockTick(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        HostScope host(*this, ss.bankHandle);
        cleanVoices(ss);
        for (auto &l : ss.lfo) tickLfo(s, l);
        for (int i = 0; i < ss.nChildren;) {
            if (soundTick(ss.child[size_t(i)])) eraseChild(ss, i);
            else ++i;
        }
        if (ss.done && ss.nChildren == 0) return ss.nVoices == 0;
        if (ss.paused) return false;
        --ss.countdown;
        while (ss.countdown <= 0 && !ss.done) doGrain(s);
        return false;
    }
    void blockStop(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        ss.done = 1;
        for (int i = 0; i < ss.nChildren; ++i) blockStop(ss.child[size_t(i)]);
        for (int i = 0; i < ss.nVoices; ++i) st_.voices[ss.voice[size_t(i)]].keyOff();
    }
    void blockSetPause(int s, bool p) {
        SoundState &ss = st_.sounds[size_t(s)];
        ss.paused = p;
        for (int i = 0; i < ss.nChildren; ++i) blockSetPause(ss.child[size_t(i)], p);
        for (int i = 0; i < ss.nVoices; ++i) st_.voices[ss.voice[size_t(i)]].paused = p;
    }
    void applyVoice(const SoundState &ss, int vi) {
        VoiceState &v = st_.voices[size_t(vi)];
        const VolPair vp = makeVolume(127, 0, ss.curVol, ss.curPan, v.gVol, v.gPan);
        v.silenced = 0;
        volL_[size_t(vi)] = adjustToGroup(vp.left, ss.group);
        volR_[size_t(vi)] = adjustToGroup(vp.right, ss.group);
    }
    void silence(int vi) {
        st_.voices[size_t(vi)].silenced = 1;
        volL_[size_t(vi)] = volR_[size_t(vi)] = 0;
    }
    // After a restore: every voice's volume from the state and this PC's volume now (a voice the game killed stays at zero)
    void restoreVolumes(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        if (ss.kind == 2) { streamApplyVolume(s); return; }
        for (int i = 0; i < ss.nVoices; ++i) {
            const int vi = ss.voice[size_t(i)];
            if (st_.voices[size_t(vi)].silenced) silence(vi);
            else applyVoice(ss, vi);
        }
        for (int i = 0; i < ss.nChildren; ++i) restoreVolumes(ss.child[size_t(i)]);
    }
    void blockRefreshVolume(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        for (int i = 0; i < ss.nVoices; ++i) applyVoice(ss, ss.voice[size_t(i)]);
        for (int i = 0; i < ss.nChildren; ++i) blockRefreshVolume(ss.child[size_t(i)]);
    }
    void blockSetVolPan(int s, s32 vol, s32 pan) {
        SoundState &ss = st_.sounds[size_t(s)];
        if (vol >= 0) { if (vol != kVolumeDontChange) ss.appVol = vol; }
        else ss.appVol = -1024 * vol / 127;
        if (pan == kPanReset) ss.appPan = sfxOf(ss).pan;
        else if (pan != kPanDontChange) ss.appPan = pan;
        const s32 nv = std::clamp(((ss.appVol * ss.origVol) >> 10) + ss.lfoVol, 0, 127);
        s32 np = (ss.appPan + ss.lfoPan) % 360;
        if (np < 0) np += 360;
        if (np == ss.curPan && nv == ss.curVol) return;
        ss.curVol = nv; ss.curPan = np;
        for (int i = 0; i < ss.nChildren; ++i) blockSetVolPan(ss.child[size_t(i)], ss.appVol * ss.origVol / 127, pan);
        for (int i = 0; i < ss.nVoices; ++i) applyVoice(ss, ss.voice[size_t(i)]);
    }
    void updatePitch(SoundState &ss) {
        ss.curPm = ss.appPm + ss.lfoPm;
        ss.curPb = std::clamp<s32>(ss.appPb + ss.lfoPb, -32768, 32767);
        for (int i = 0; i < ss.nVoices; ++i) {
            VoiceState &v = st_.voices[ss.voice[size_t(i)]];
            const auto n = pitchBend(v.tone, ss.curPb, ss.curPm, ss.note, ss.fine);
            v.pitch = note2Pitch(v.tone.centerNote, v.tone.centerFine, n.first, n.second);
        }
    }
    void blockSetPMod(int s, s32 m) {
        SoundState &ss = st_.sounds[size_t(s)];
        for (int i = 0; i < ss.nChildren; ++i) blockSetPMod(ss.child[size_t(i)], m);
        ss.appPm = m;
        updatePitch(ss);
    }
    void blockSetPBend(int s, s32 b) {
        SoundState &ss = st_.sounds[size_t(s)];
        for (int i = 0; i < ss.nChildren; ++i) blockSetPBend(ss.child[size_t(i)], b);
        ss.appPb = b;
        updatePitch(ss);
    }

    // A random LFO level: the draws one after the other, so every compiler takes them in the same order
    s32 randomHold() {
        const s32 level = s32(rnd() & 0x7fff);
        const s32 sign = s32(rnd() & 1);
        return -level * sign;
    }
    s32 regValue(const SoundState &ss, s32 v, bool asPan) {   // negative parameters: -1..-4 the sound's registers, -5 random, -6.. globals
        if (v >= 0) return v;
        s32 r;
        if (v >= -4) r = ss.regs[size_t(-v - 1)];
        else if (v == -5) return asPan ? s32(rnd() % 360) : s32(rnd() % 0x7f);
        else r = st_.blockReg[size_t(std::min(-v - 6, 31))];
        return asPan ? 360 * std::min(std::abs(r), 127) / 127 : r;
    }
    s8 &reg(SoundState &ss, int r) { return r < 0 ? st_.blockReg[size_t(std::min(-r - 1, 31))] : ss.regs[size_t(r & 3)]; }

    void doGrain(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        const s32 ret = runGrain(s, sfxOf(ss).grains[size_t(ss.nextGrain)]);
        const Sfx &sfx = sfxOf(ss);   // a BRANCH moved the sound to another sfx
        if (ss.skipGrains && --ss.grainsToPlay == 0) { ss.nextGrain += ss.grainsToSkip; ss.skipGrains = 0; }
        if (++ss.nextGrain >= int(sfx.grains.size()) || ss.nextGrain < 0) { ss.done = 1; return; }
        ss.countdown = sfx.grains[size_t(ss.nextGrain)].delay + ret;
    }
    int findGrain(const SoundState &ss, u32 type, int from, int dir, int mark = -1) const {
        const Sfx &sfx = sfxOf(ss);
        for (int i = from; i >= 0 && i < int(sfx.grains.size()); i += dir)
            if (sfx.grains[size_t(i)].type == type && (mark < 0 || sfx.grains[size_t(i)].param(0) == mark)) return i;
        return -1;
    }
    s32 runGrain(int s, const Grain &g);
    void tickLfo(int s, Lfo &l);

    // ---- streams (.VPK/.VAG: music, voices, cutscenes)
    // " KPV": u32 bytes per channel, u32 data start, u32 size of the block pair (all channels), u32 Hz, u32 channels,
    // {u16 vol, u16 pan} per channel.
    // "VAGp" (big-endian): mono, data from 0x30 on, the size at 0x0c. Interleaved channels are separated by the loader (no end flags in
    // the blocks). `head` is the first sector. A stream is at most 64 MiB.
    static bool parseStreamHeader(const u8 *head, StreamHeader &h) {
        if (std::memcmp(head, " KPV", 4) == 0) {
            h.perCh = rd32(head + 4); h.start = rd32(head + 8); h.inter = rd32(head + 12); h.rate = rd32(head + 16); h.nch = rd32(head + 20);
            if (h.nch < 1 || h.nch > 2 || h.inter == 0 || h.inter % (16 * h.nch)) return false;
            h.inter /= h.nch;   // the field is the size of the left+right pair (0xA000): each channel has 0x5000 blocks
            if (h.nch == 2)
                for (u32 c = 0; c < 2; ++c) { h.vol[c] = std::min<s32>(rd16(head + 0x18 + 4 * c), 127); h.pan[c] = rd16(head + 0x1a + 4 * c); }
        } else if (std::memcmp(head, "VAGp", 4) == 0) {
            auto be = [&](size_t o) { return (u32(head[o]) << 24) | (u32(head[o + 1]) << 16) | (u32(head[o + 2]) << 8) | head[o + 3]; };
            h.start = 0x30; h.nch = 1; h.rate = be(0x10);
            h.perCh = be(0x0c); h.inter = h.perCh;
            if (h.rate == 0) h.rate = 44100;
        } else {
            return false;
        }
        return streamInRange(h.start, h.perCh, h.inter, h.nch);
    }
    // The values a stream's load works from, as a header may give them and as a restored state names them (StreamName: it may come from
    // another player's machine): 1 or 2 channels, at most 64 MB of samples in all from within the file's first 64 MB, and channel
    // turns of whole blocks (fillStream divides by them; their pair stays within 32 bits on every build)
    // The sectors fillStream reads for a stream of that place (from the one holding byte `start` to the one holding its data region's
    // last byte), and whether its last one is within 32 bits of sectors from its lsn. For a place streamInRange accepts
    static uint64_t readSectors(const StreamName &n) {
        const uint64_t pair = uint64_t(n.inter) * n.nch, turns = (uint64_t(n.perCh) + n.inter - 1) / n.inter;
        const uint64_t total = (turns - 1) * pair + uint64_t(n.nch - 1) * n.inter + (uint64_t(n.perCh) - (turns - 1) * n.inter);
        return (uint64_t(n.start) + total + 2047) / 2048 - n.start / 2048;
    }
    static bool placeOnDisc(const StreamName &n) { return uint64_t(n.lsn) + n.start / 2048 + readSectors(n) <= (uint64_t(1) << 32); }
    static bool streamInRange(u32 start, u32 perCh, u32 inter, u32 nch) {
        constexpr u32 kMax = 64u << 20;
        if (nch < 1 || nch > 2 || perCh == 0 || perCh > kMax / nch || start > kMax) return false;
        return inter != 0 && inter <= kMax / nch && (nch == 1 || inter % 16 == 0);
    }
    // Whether a sound plays this load's samples (under m_)
    bool played(const StreamLoad &l) const {
        for (int s = 0; s < kMaxSounds; ++s)
            if (st_.sounds[size_t(s)].kind == 2 && streamData_[size_t(2 * s)] == l.bytes[0]) return true;
        return false;
    }
    // The oldest loads that may go make room for a new one: finished ones, and parked ones whose samples nothing else holds (no sound,
    // no snapshot a rollback could restore). One that must stay (loading, or parked and held) is passed over (under m_)
    void makeRoom() {
        for (size_t i = loads_.size(); i > 0 && loads_.size() >= kStreamLoads; --i) {
            const StreamLoad &l = *loads_[i - 1];
            if (l.done || (l.parked && l.bytes[0].use_count() == 1)) loads_.erase(loads_.begin() + ptrdiff_t(i - 1));
        }
    }
    // A parked load that a sound plays again (the game starts it, a rollback restores a state playing it) goes back in the queue (under m_)
    void unpark(const std::shared_ptr<StreamLoad> &l) {
        if (!l->parked) return;
        l->parked = false;
        {
            std::lock_guard<std::mutex> lg(loadM_);
            loadQueue_.push_back(l);
            if (!loadThread_.joinable()) loadThread_ = std::thread([this] { loaderMain(); });
        }
        loadCv_.notify_all();
    }
    // The loader thread: one stream at a time, in runs of kLoadRunSectors, each run's bytes dealt to the channels and the filled marks
    // published after it. A read that fails leaves the rest of the stream silent (what was in plays on)
    static constexpr u32 kLoadRunSectors = 512;   // 1 MiB: the browser's disc comes in 1 MiB chunks
    void loaderMain() {
        for (;;) {
            std::shared_ptr<StreamLoad> l;
            bool oneRun = false;
            {
                std::unique_lock<std::mutex> lk(loadM_);
                for (;;) {   // the first stream that may load now: music waits for frames, a voice behind it does not
                    if (loadStop_) return;
                    const auto now = std::chrono::steady_clock::now();
                    const auto ready = std::find_if(loadQueue_.begin(), loadQueue_.end(), [&](const std::shared_ptr<StreamLoad> &s) {
                        if (loadNow_) return true;
                        if (s->music && musicHeld_) return false;
                        if (s->nextSector) return now >= s->resumeAt;   // a paced load under way: its pause, then it goes on
                        return (s->stageSeq && stageSeq_.load() >= s->stageSeq) || (s->startFrame ? framesRun_.load(std::memory_order_relaxed) >= s->startFrame : std::chrono::steady_clock::now() >= s->notBefore);
                    });
                    if (ready != loadQueue_.end()) { l = *ready; loadQueue_.erase(ready); break; }
                    if (loadQueue_.empty()) loadCv_.wait(lk);
                    else loadCv_.wait_for(lk, std::chrono::milliseconds(20));
                }
                loadBusy_ = true;
                oneRun = l->paced && !loadNow_;
            }
            const auto runFrom = std::chrono::steady_clock::now();
            const bool finished = fillStream(*l, oneRun);
            if (finished) l->done.store(true);
            {
                std::lock_guard<std::mutex> lk(loadM_);
                loadBusy_ = false;
                if (!finished) {   // as long again off the line after a download; a run that came at once (cached) goes on at once
                    const auto runEnd = std::chrono::steady_clock::now();
                    l->resumeAt = runEnd - runFrom >= std::chrono::milliseconds(kAtOnceMs) ? runEnd + (runEnd - runFrom) : runEnd;
                    loadQueue_.push_front(l);
                }
            }
            loadCv_.notify_all();
        }
    }
    // Reads the rest of the stream's samples, or only its next run with `oneRun`; true once all are in (or a read failed: the rest stays
    // silent)
    static bool fillStream(StreamLoad &l, bool oneRun = false) {
        // the data region ends with the last channel's last piece: each channel's piece of the last turn is padded to a whole turn
        const size_t pair = size_t(l.inter) * l.nch, turns = (size_t(l.perCh) + l.inter - 1) / l.inter;
        const size_t total = (turns - 1) * pair + size_t(l.nch - 1) * l.inter + (size_t(l.perCh) - (turns - 1) * l.inter);
        const u32 firstSector = l.start / 2048, skip = l.start % 2048;
        const u32 sectors = u32((size_t(l.start) + total + 2047) / 2048);
        std::vector<u8> buf(size_t(kLoadRunSectors) * 2048);
        size_t done = l.doneBytes;   // bytes of the data region dealt so far
        if (!l.nextSector) l.begunAt = std::chrono::steady_clock::now();
        u32 s = l.nextSector ? l.nextSector : firstSector;
        bool failed = false;
        for (unsigned runs = 0; s < sectors && done < total && !(oneRun && runs == 1); ++runs) {
            const u32 n = std::min<u32>(kLoadRunSectors, sectors - s);
            if (!l.read || !l.read(l.lsn + s, n, buf.data())) { log("[snd] stream at LSN %u: read failed at sector %u, the rest is silent\n", l.lsn, s); failed = true; break; }
            const size_t from = s == firstSector ? skip : 0;
            size_t take = std::min<size_t>(size_t(n) * 2048 - from, total - done);
            const u8 *src = buf.data() + from;
            while (take > 0) {   // the piece of a channel's turn this run holds
                const size_t k = done / pair, r = done % pair, c = r / l.inter, w = r % l.inter;
                const size_t n1 = std::min(size_t(l.inter) - w, take), at = k * l.inter + w;
                if (at < l.perCh) std::memcpy(l.bytes[c]->data() + at, src, std::min(n1, size_t(l.perCh) - at));
                done += n1; src += n1; take -= n1;
            }
            for (u32 c = 0; c < l.nch; ++c) {   // filled: the whole turns dealt, plus this channel's part of the turn under way
                const size_t turns = done / pair, rem = done % pair;
                const size_t f = turns * l.inter + (rem > c * size_t(l.inter) ? std::min<size_t>(l.inter, rem - c * size_t(l.inter)) : 0);
                l.filled[c].store(u32(std::min<size_t>(f, l.perCh)), std::memory_order_release);
            }
            s += n;
        }
        l.nextSector = s;
        l.doneBytes = done;
        const bool finished = failed || s >= sectors || done >= total;
        if (finished)
            log("[snd] stream at LSN %u: %zu KiB in %.0f ms%s\n", l.lsn, done >> 10,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - l.begunAt).count(), l.paced ? " (paced)" : "");
        return finished;
    }
    u32 startStream(const StreamData &sd, s32 vol, s32 pan, int group) {
        const int s = allocSound();
        if (s < 0) return 0;
        SoundState &ss = st_.sounds[size_t(s)];
        ss.kind = 2;
        ss.group = group;
        ss.vol = vol;
        ss.pan = pan;
        ss.nch = u8(sd.channels);
        streamName_[size_t(s)] = sd.name;
        for (u32 c = 0; c < sd.channels; ++c) {
            const int vi = allocVoice();
            if (vi < 0) {
                ss.nch = u8(c);
                destroySound(s);
                return 0;
            }
            VoiceState &v = st_.voices[size_t(vi)];
            streamData_[size_t(2 * s + int(c))] = sd.data[c];
            voiceData_[size_t(vi)] = sd.data[c]->data();
            v.envelope = 0;
            v.srcKind = 2;
            v.srcId = u32(2 * s) + c;
            v.channel = u8(c);
            v.src.size = u32(sd.data[c]->size());
            v.src.honorFlags = 0;
            v.pitch = u16(std::min<u32>(sd.rate * 4096u / kRate, 0x3fff));
            ss.voice[c] = u16(vi);
            ss.chVol[c] = sd.vol[c];
            ss.chPan[c] = sd.pan[c];
        }
        streamApplyVolume(s);
        for (u32 c = 0; c < sd.channels; ++c) {
            const int vi = ss.voice[c];
            avail_[size_t(vi)] = availOf(st_.voices[size_t(vi)]);
            st_.voices[size_t(vi)].keyOn(voiceData_[size_t(vi)], avail_[size_t(vi)], histOf(vi));
        }
        const u32 h = newHandle();
        ss.handle = h;
        st_.root[st_.nRoots++] = u16(s);
        return h;
    }
    void streamApplyVolume(int s) {
        SoundState &ss = st_.sounds[size_t(s)];
        const s32 v127 = std::clamp(ss.vol * 127 / 0x400, 0, 127);
        for (int c = 0; c < ss.nch; ++c) {
            const VolPair vp = makeVolume(127, 0, v127, ss.pan, ss.chVol[size_t(c)], ss.chPan[size_t(c)]);
            volL_[ss.voice[size_t(c)]] = adjustToGroup(vp.left, ss.group);
            volR_[ss.voice[size_t(c)]] = adjustToGroup(vp.right, ss.group);
        }
    }
    bool streamTick(int s) {
        const SoundState &ss = st_.sounds[size_t(s)];
        for (int c = 0; c < ss.nch; ++c)
            if (!st_.voices[ss.voice[size_t(c)]].dead) return false;
        return true;
    }
    void streamStop(int s) {
        const SoundState &ss = st_.sounds[size_t(s)];
        for (int c = 0; c < ss.nch; ++c) st_.voices[ss.voice[size_t(c)]].dead = 1;
    }
    void streamSetPause(int s, bool p) {
        SoundState &ss = st_.sounds[size_t(s)];
        ss.paused = p;
        for (int c = 0; c < ss.nch; ++c) st_.voices[ss.voice[size_t(c)]].paused = p;
    }
    void streamSetVolPan(int s, s32 v, s32 p) {
        SoundState &ss = st_.sounds[size_t(s)];
        if (v != kVolumeDontChange) ss.vol = v >= 0 ? v : -1024 * v / 127;
        if (p != kPanDontChange && p != kPanReset) ss.pan = p;
        else if (p == kPanReset) ss.pan = 0;
        streamApplyVolume(s);
    }

    // ---- rollback state
    void saveState(rollback::Writer &w) const {
        w.pod(kStateTag);
        w.pod(u32(sizeof st_));
        if (!saveBuf_) saveBuf_ = std::make_unique<EngineState>();
        *saveBuf_ = st_;   // without the port's own sounds and banks' rows: a snapshot is the game's state, and equal in every player's hands
        for (int i = kMaxSounds - kHostSounds; i < kMaxSounds; ++i) saveBuf_->sounds[size_t(i)] = SoundState{};
        for (int i = kMaxVoices - kHostVoices; i < kMaxVoices; ++i) saveBuf_->voices[size_t(i)] = VoiceState{};
        for (int i = kGameBanks; i < kBankSlots; ++i)   // a mod bank's rows are the game's (loadModBank)
            if (!slots_[size_t(i)].game) saveBuf_->cycle[size_t(i)].fill(0);
        for (int i = 0; i < kMaxVoices - kHostVoices; ++i) {   // what a stream voice decoded depends on how much of the stream this PC has: not state
            VoiceState &v = saveBuf_->voices[size_t(i)];
            if (v.used && v.srcKind == 2) { v.src.h1 = v.src.h2 = 0; v.fifo.fill(0); }
        }
        w.bytes(saveBuf_.get(), sizeof st_);
        // each stream: where it is on the disc, then its channels' samples, which a load of that place makes again (Writer::blob's remade)
        for (int s = 0; s < kMaxSounds; ++s)
            if (st_.sounds[size_t(s)].kind == 2) {
                const StreamName &n = streamName_[size_t(s)];
                w.pod(n);
                for (int c = 0; c < st_.sounds[size_t(s)].nch; ++c) w.blob(streamData_[size_t(2 * s + c)], n.lsn != 0);
            }
    }
    void loadState(rollback::Reader &r);
    // A restored stream voice's decoder history and fifo (zeros in a snapshot): decoded again from the ring's history before the blocks
    // the fifo holds, or, when the ring has no record of them (a drop-in, the voice freed in between), from the stream's start
    void rebuildHistory(int i) {
        VoiceState &v = st_.voices[size_t(i)];
        const u8 *data = voiceData_[size_t(i)];
        const u32 avail = availOf(v);
        BlockHistory *ring = histOf(i);
        const u32 n = u32(std::clamp(v.count, 0, 64));
        const u32 blocks = std::min((n + 27) / 28, v.src.pos / 16);
        const u32 from = v.src.pos - 16 * blocks;
        AdpcmPos d;
        d.size = v.src.size; d.honorFlags = v.src.honorFlags;
        const BlockHistory &h = ring[(from / 16) & (kHistoryBlocks - 1)];
        if (h.pos == from && h.data == data) { d.pos = from; d.h1 = h.h1; d.h2 = h.h2; }
        else {
            s16 out[28];
            while (d.pos < from && d.block(data, out, avail)) {}
            d.pos = from; d.ended = 0;
        }
        std::array<s16, 3 * 28> samples{};
        for (u32 b = 0; b < blocks; ++b) {
            const BlockHistory before{d.pos, data, d.h1, d.h2};
            if (!d.block(data, &samples[28 * b], avail)) break;
            ring[(before.pos / 16) & (kHistoryBlocks - 1)] = before;
        }
        v.fifo.fill(0);
        const u32 take = std::min(n, 28 * blocks);   // the fifo's last samples, decoded again
        for (u32 k = n - take; k < n; ++k) v.fifo[size_t((v.head + int(k)) & 63)] = samples[28 * blocks - n + k];
        v.src.h1 = d.h1; v.src.h2 = d.h2;
    }
    // Whether `want` (read from a snapshot, perhaps another player's) only holds values the engine can run. `bankAt` says which bank
    // each table slot would hold, `blobs` the streams' samples
    bool valid(const EngineState &want, const std::array<std::shared_ptr<Bank>, kBankSlots> &bankAt, const std::array<u32, kBankSlots> &handleAt,
               const std::array<rollback::Blob, 2 * kMaxSounds> &blobs) const;

    mutable std::mutex m_;
    Reader reader_;
    EngineState st_;
    std::array<BankSlot, kBankSlots> slots_{};
    std::vector<Retired> retired_;
    std::array<rollback::Blob, 2 * kMaxSounds> streamData_{};   // the samples of stream sound s's channel c at 2 * s + c (a snapshot shares them)
    std::array<StreamName, kMaxSounds> streamName_{};            // where stream sound s's samples are on the disc (a snapshot saves it)
    std::array<const u8 *, kMaxVoices> voiceData_{};            // where each used voice's samples are (found again after a restore)
    std::array<u16, kMaxVoices> fadeLeft_{};                    // a stream whose samples came late: output samples of fade-in still to run (not state: only what is heard)
    std::array<bool, kMaxVoices> noSamples_{};                  // a stream voice that has run past its samples' mark, silent: its first block to come fades in
    std::array<u32, kMaxVoices> avail_{};                       // how many bytes of each voice's samples are in (render reads it once per call)
    std::array<std::vector<BlockHistory>, kMaxVoices> hist_{};  // a stream voice's ring of block histories (empty for the other voices)
    std::vector<std::shared_ptr<StreamLoad>> loads_;            // the streams loaded or loading, newest first (under m_)
    std::deque<std::shared_ptr<StreamLoad>> loadQueue_;         // under loadM_: what the loader thread has yet to fill
    std::mutex loadM_;
    std::condition_variable loadCv_;
    std::thread loadThread_;
    bool loadStop_ = false, loadBusy_ = false, loadNow_ = false;   // loadNow_: every queued stream loads, whatever frame it is (waitStreams)
    bool musicHeld_ = false;                                       // under loadM_: holdMusic
#ifdef __EMSCRIPTEN__
    u32 musicLoadFrames_ = kMusicLoadFrames, musicLoadDelayMs_ = 20000;   // the page build: a download; the stage on screen opens it sooner
#else
    u32 musicLoadFrames_ = 0, musicLoadDelayMs_ = 0;                      // a desktop build reads a file
#endif
    std::atomic<u32> framesRun_{0};
    std::atomic<u32> stageSeq_{0};                                 // stages drawn so far (stageOnScreen)                                // frames_, for the loader thread
    int voiceHigh_ = 0;   // every used voice is below this index
    std::array<std::atomic<int>, 2> player_{{100, 100}};   // setPlayerVolume: this PC's effects and music percent
    bool hostSound_ = false;
    u32 hostRng_ = 0x989u, hostHandle_ = 0, nHostRoots_ = 0;   // the port's own sounds: generator, handles and the list of them (none of it is game state)
    std::array<u16, kHostSounds> hostRoot_{};
    std::array<s32, kMaxVoices> volL_{}, volR_{};   // each voice's volume on this PC: made from the state and this PC's volume
    mutable std::unique_ptr<EngineState> saveBuf_;
    std::vector<s16> frameBuf_;
    std::unique_ptr<EngineState> restoreBuf_;
    u32 hostBanks_ = 0, frames_ = 0, refused_ = 0, peakSounds_ = 0, peakVoices_ = 0;
    s16 scratch_ = 0;
    std::atomic<bool> frameLocked_{false};
    bool mixUnheard_ = false;   // setMixUnheard (game thread only)
    bool unheardBySample_ = false;   // setUnheardBySample (game thread only)
    std::mutex ringM_;
    std::deque<std::array<s16, 2>> ring_;   // frame-locked sound: mixed on the game thread, drained by the audio thread
    std::function<void(const s16 *, size_t)> sink_;   // setSink (game thread only)
    std::function<size_t()> sinkQueued_;
    std::thread pumpThread_;
    std::atomic<bool> pumpRun_{false};
    std::function<bool()> sinkFailed_;
    std::function<void()> fallback_;
    std::chrono::steady_clock::time_point lastPump_;
    bool pumped_ = false;
};

// ---------------------------------------------------------------- bank sounds: the grains

inline s32 Lfo::get(s32 mult) {
    const s32 step = (nextStep >> 16) & 2047;
    nextStep += mult * stepSize;
    if (nextStep > 0x7ffffff) nextStep -= 0x8000000;
    s32 r = 0;
    switch (type) {
    case Sine: r = lfoSine()[size_t(step)]; break;
    case Square: r = step >= hold1 ? -32767 : 32767; break;
    case Triangle: r = step < 512 ? 0x7fff * step / 512 : step >= 1536 ? 0x7fff * (step - 1536) / 512 - 0x7fff : 0x7fff - 65534 * (step - 512) / 1024; break;
    case Saw: r = step >= 1024 ? 0x7fff * (step - 1024) / 1024 - 0x7fff : 0x7fff * step / 1023; break;
    case Rand: r = hold1; break;   // the random value is drawn in tickLfo
    default: break;
    }
    return (setupFlags & 1) ? -r : r;
}

inline s32 Engine::runGrain(int s, const Grain &g) {
    SoundState &ss = st_.sounds[size_t(s)];
    const Bank &bk = bankOf(ss);
    switch (g.type) {
    case G_TONE:
    case G_TONE2: {
        ss.curVol = std::clamp(((ss.appVol * ss.origVol) >> 10) + ss.lfoVol, 0, 127);
        ss.curPan = (ss.appPan + ss.lfoPan) % 360;
        if (ss.curPan < 0) ss.curPan += 360;
        const Tone t = g.tone();
        if (t.flags & 8) return 0;   // noise: not used by WotM
        if (t.sample >= bk.samples.size()) return 0;
        const s32 gVol = std::max(regValue(ss, t.vol, false), 0);
        const s32 gPan = regValue(ss, t.pan, true) % 360;
        if (ss.nVoices >= kMaxSoundVoices) { refuse("voice"); return 0; }
        const int vi = allocVoice();
        if (vi < 0) return 0;
        VoiceState &v = st_.voices[size_t(vi)];
        v.tone = t;
        v.gVol = gVol;
        v.gPan = gPan;
        v.srcKind = 1;
        v.srcId = ss.bankHandle;
        voiceData_[size_t(vi)] = bk.samples.data();
        v.src.size = u32(bk.samples.size());
        v.src.pos = v.src.loop = t.sample;
        v.adsr.reg = u32(t.adsr1) | (u32(t.adsr2) << 16);
        const auto n = pitchBend(t, ss.curPb, ss.curPm, ss.note, ss.fine);
        v.pitch = note2Pitch(t.centerNote, t.centerFine, n.first, n.second);
        v.paused = ss.paused;
        applyVoice(ss, vi);
        v.keyOn(voiceData_[size_t(vi)]);
        ss.voice[ss.nVoices++] = u16(vi);
        return 0;
    }
    case G_LFO: {
        const u8 which = g.raw[0] & 3;
        Lfo &l = ss.lfo[which];
        l = Lfo{};
        l.target = g.raw[1];
        if (l.target == Lfo::None || l.target > Lfo::PBend) { l.type = Lfo::Off; return 0; }
        l.type = g.raw[3];
        l.setupFlags = u8(rd16(g.raw + 8));
        l.depth = s16(rd16(g.raw + 6));
        l.stepSize = s32(rd32(g.raw + 12));
        if (l.type == Lfo::Square) l.hold1 = rd16(g.raw + 4);
        l.nextStep = (l.setupFlags & 2) ? s32((rnd() & 0x7ff) << 16) : s32(rd16(g.raw + 10)) << 16;
        if (l.type == Lfo::Rand) { l.hold1 = randomHold(); l.hold2 = 1; }
        switch (l.target) {
        case Lfo::Volume: l.range = (sfxOf(ss).vol * l.depth) >> 10; break;
        case Lfo::Pan: l.range = (180 * l.depth) >> 10; break;
        case Lfo::PMod: l.range = (6096 * l.depth) >> 10; break;
        case Lfo::PBend: l.range = (0x7fff * l.depth) >> 10; break;
        }
        tickLfo(s, l);
        return 0;
    }
    case G_STARTCHILD: {
        const s32 idx = g.i32(12);
        if (idx < 0 || idx >= s32(bk.sounds.size())) return 0;
        const s32 vol = std::clamp(std::abs(regValue(ss, g.i32(0), false)), 0, 127);
        const s32 pan = regValue(ss, g.i32(4), true);
        const int c = newBlock(ss.bankHandle, idx, vol, pan, ss.appVol * ss.origVol / 127, ss.appPan, ss.appPm, ss.appPb, &ss.regs);
        if (c < 0) return 0;
        if (ss.nChildren >= kMaxChildren) { destroySound(c); refuse("child sound"); return 0; }
        st_.sounds[size_t(c)].parent = s16(s);
        ss.child[ss.nChildren++] = s16(c);
        return 0;
    }
    case G_STOPCHILD: {
        const s32 idx = g.i32(12);
        if (idx < 0 || idx >= s32(bk.sounds.size())) return 0;
        for (int i = 0; i < ss.nChildren;) {
            if (st_.sounds[size_t(ss.child[size_t(i)])].sfxIndex == u32(idx)) eraseChild(ss, i);
            else ++i;
        }
        return 0;
    }
    case G_BRANCH: {
        const s32 idx = g.i32(12);
        if (idx < 0 || idx >= s32(bk.sounds.size())) return 0;
        for (int i = 0; i < ss.nVoices; ++i) { st_.voices[ss.voice[size_t(i)]].keyOff(); silence(ss.voice[size_t(i)]); }
        const Sfx &next = bk.sounds[size_t(idx)];
        ss.sfxIndex = u32(idx);
        ss.origVol = next.vol; ss.origPan = next.pan;
        ss.curVol = (ss.appVol * next.vol) >> 10;
        ss.group = next.group;
        ss.nextGrain = -1;
        ss.skipGrains = 0; ss.grainsToPlay = ss.grainsToSkip = 0;
        return 0;   // doGrain adds the delay of the new sound's grain 0
    }
    case G_LOOP_END: { const int i = findGrain(ss, G_LOOP_START, ss.nextGrain - 1, -1); if (i >= 0) ss.nextGrain = i - 1; return 0; }
    case G_LOOP_CONTINUE: { const int i = findGrain(ss, G_LOOP_END, ss.nextGrain + 1, 1); if (i >= 0) ss.nextGrain = i; return 0; }
    case G_STOP: ss.done = 1; return 0;
    case G_RAND_PLAY: {
        const int options = std::max<int>(g.param(0), 1), cnt = g.param(1);
        s16 &last = cycleOf(ss, g);
        int r = int(rnd() % u32(options));
        if (r == last && ++r >= options) r = 0;
        last = s16(r);
        ss.nextGrain += r * cnt;
        ss.grainsToPlay = cnt + 1;
        ss.grainsToSkip = (options - 1 - r) * cnt;
        ss.skipGrains = 1;
        return 0;
    }
    case G_RAND_DELAY: { const s32 a = g.i32(0) + 0; return a > 0 ? s32(rnd() % u32(a)) : 0; }
    case G_RAND_PB: {
        const s32 pb = g.param(0);
        blockSetPBend(s, pb * ((0xffff * s32(rnd() % 0x7fff)) / 0x7fff - 0x8000) / 100);
        return 0;
    }
    case G_ADD_PB: blockSetPBend(s, std::clamp<s32>(ss.curPb + 0x7fff * g.param(0) / 127, -32768, 32767)); return 0;
    case G_PB: { const s32 pb = g.param(0); blockSetPBend(s, pb >= 0 ? 0x7fff * pb / 127 : -0x8000 * pb / -128); return 0; }
    case G_SET_REG: reg(ss, g.param(0)) = s8(g.param(1)); return 0;
    case G_SET_REG_RAND: {
        const s32 lo = g.param(1), range = std::max(g.param(2) - lo + 1, 1);
        reg(ss, g.param(0)) = s8(s32(rnd() % u32(range)) + lo);
        return 0;
    }
    case G_INC_REG: { s8 &r = reg(ss, g.param(0)); r = s8(std::clamp(r + 1, -128, 127)); return 0; }
    case G_DEC_REG: { s8 &r = reg(ss, g.param(0)); r = s8(std::clamp(r - 1, -128, 127)); return 0; }
    case G_ADD_REG: { s8 &r = reg(ss, g.param(1)); r = s8(std::clamp(r + g.param(0), -128, 127)); return 0; }
    case G_COPY_REG: { const s8 v = reg(ss, g.param(0)); reg(ss, g.param(1)) = v; return 0; }
    case G_TEST_REG: {
        const s32 v = reg(ss, g.param(0)), action = g.param(1), cmp = g.param(2);
        if ((action == 0 && v >= cmp) || (action == 1 && v != cmp) || (action >= 2 && cmp >= v)) ++ss.nextGrain;
        return 0;
    }
    case G_GOTO_MARKER: { const int i = findGrain(ss, G_MARKER, 0, 1, g.param(0)); if (i >= 0) ss.nextGrain = i - 1; return 0; }
    case G_GOTO_RANDOM_MARKER: {
        const s32 lo = g.param(0), range = std::max(g.param(1) - lo + 1, 1);
        const int i = findGrain(ss, G_MARKER, 0, 1, s32(rnd() % u32(range)) + lo);
        if (i >= 0) ss.nextGrain = i - 1;
        return 0;
    }
    case G_WAIT_ALL_VOICES:
        cleanVoices(ss);
        if (ss.nVoices) { --ss.nextGrain; return 1; }
        return 0;
    case G_PLAY_CYCLE: {
        const int size = std::max<int>(g.param(0), 1), cnt = g.param(1);
        s16 &last = cycleOf(ss, g);
        const int a = last;
        last = s16((a + 1) % size);
        ss.nextGrain += cnt * a;
        ss.grainsToPlay = cnt + 1;
        ss.grainsToSkip = (size - 1 - a) * cnt;
        ss.skipGrains = 1;
        return 0;
    }
    case G_KEY_OFF: for (int i = 0; i < ss.nVoices; ++i) st_.voices[ss.voice[size_t(i)]].keyOff(); return 0;
    case G_KILL_VOICES:
        for (int i = 0; i < ss.nVoices; ++i) { st_.voices[ss.voice[size_t(i)]].keyOff(); silence(ss.voice[size_t(i)]); }
        return 0;
    case G_ON_STOP_MARKER: ss.nextGrain = int(sfxOf(ss).grains.size()) - 1; return 0;
    default: return 0;   // NULL, XREF, PLUGIN, CONTROL_NULL, LOOP_START, MARKER
    }
}

// LFO: steps every 2 ticks of 240 Hz and pushes this sound's volume/pan/pitch
inline void Engine::tickLfo(int s, Lfo &l) {
    SoundState &ss = st_.sounds[size_t(s)];
    ++l.tick;
    if (l.target == Lfo::None || l.type == Lfo::Off || (l.tick & 1) == 0) return;
    if (l.type == Lfo::Rand) {
        const s32 step = (l.nextStep >> 16) & 2047;
        if (step >= 1024 && l.hold2 == 1) { l.hold2 = 0; l.hold1 = 2 * (s32(rnd() & 0x7fff) - 0x3fff); }
        else if (step < 1024 && l.hold2 == 0) { l.hold2 = 1; l.hold1 = randomHold(); }
    }
    const s32 v = l.get(2);
    switch (l.target) {
    case Lfo::Volume: { const s32 x = (l.range * (v - 0x7fff)) >> 16; if (x != ss.lfoVol) { ss.lfoVol = x; blockSetVolPan(s, kVolumeDontChange, kPanDontChange); } break; }
    case Lfo::Pan: { const s32 x = (l.range * v) >> 15; if (x != ss.lfoPan) { ss.lfoPan = x; blockSetVolPan(s, kVolumeDontChange, kPanDontChange); } break; }
    case Lfo::PMod: { const s32 x = (v * l.range) >> 15; if (x != ss.lfoPm) { ss.lfoPm = x; updatePitch(ss); } break; }
    case Lfo::PBend: { const s32 x = (v * l.range) >> 15; if (x != ss.lfoPb) { ss.lfoPb = x; updatePitch(ss); } break; }
    default: break;
    }
}

// ---------------------------------------------------------------- Engine: rollback state (rollbackPiece)

inline bool Engine::valid(const EngineState &want, const std::array<std::shared_ptr<Bank>, kBankSlots> &bankAt,
                          const std::array<u32, kBankSlots> &handleAt, const std::array<rollback::Blob, 2 * kMaxSounds> &blobs) const {
    auto bankFor = [&](u32 h) -> const Bank * {   // the game's banks and the mod banks it plays: the port's own are not in a snapshot
        for (int i = 0; h && i < kBankSlots; ++i)
            if (handleAt[size_t(i)] == h && (i < kGameBanks || slots_[size_t(i)].game)) return bankAt[size_t(i)].get();
        return nullptr;
    };
    if (want.tickPhase < 0 || want.tickPhase >= kTickSamples || want.nRoots > u32(kMaxSounds) || want.mono > 1) return false;
    for (int i = 0; i < kGameBanks; ++i) {   // the game's banks: a handle of the game's counter, in one slot only
        const u32 h = want.bankHandle[size_t(i)];
        if (h && (h < kGameBankBase || h >= kHostBankBase)) return false;
        for (int j = 0; h && j < i; ++j)
            if (want.bankHandle[size_t(j)] == h) return false;
    }
    for (s32 m : want.master)
        if (m < 0 || m > 0x400) return false;
    for (int i = kMaxSounds - kHostSounds; i < kMaxSounds; ++i)   // nothing of the port's own sounds
        if (want.sounds[size_t(i)].kind) return false;
    for (int i = kMaxVoices - kHostVoices; i < kMaxVoices; ++i)
        if (want.voices[size_t(i)].used) return false;
    std::array<u8, kMaxVoices> owned{};
    for (int i = 0; i < kMaxVoices; ++i) {
        const VoiceState &v = want.voices[size_t(i)];
        if (!v.used) continue;
        if (v.head < 0 || v.head > 63 || v.count < 0 || v.count > 64 || v.adsr.phase > Adsr::Stopped) return false;
        if (v.adsr.shift > 31 || v.adsr.step < -8 || v.adsr.step > 7 || v.adsr.exp > 1 || v.adsr.decrease > 1) return false;   // a shift is by less than a word
        size_t dataBytes = 0;
        if (v.srcKind == 1) {
            const Bank *b = bankFor(v.srcId);
            if (!b) return false;
            dataBytes = b->samples.size();
        } else if (v.srcKind == 2) {
            const u32 sound = v.srcId / 2, c = v.srcId & 1;
            if (sound >= u32(kMaxSounds - kHostSounds) || want.sounds[sound].kind != 2 || c >= want.sounds[sound].nch) return false;
            const rollback::Blob &b = blobs[v.srcId];
            if (!b) return false;
            dataBytes = b->size();
        } else if (v.srcKind != 0) {
            return false;
        }
        if (!readerInRange(v.src, dataBytes)) return false;
    }
    std::array<u8, kMaxSounds> reached{};
    auto visit = [&](auto &&self, int s, int depth) -> bool {
        if (s < 0 || s >= kMaxSounds - kHostSounds || depth > 4 || reached[size_t(s)]) return false;
        const SoundState &ss = want.sounds[size_t(s)];
        reached[size_t(s)] = 1;
        if (ss.kind != 1 && ss.kind != 2) return false;
        if (!groupInRange(ss.group)) return false;
        const int nv = ss.kind == 1 ? ss.nVoices : ss.nch;
        if (ss.kind == 1) {
            const Bank *b = bankFor(ss.bankHandle);
            if (!b || ss.sfxIndex >= b->sounds.size() || ss.nVoices > kMaxSoundVoices || ss.nChildren > kMaxChildren) return false;
            if (!nextGrainInRange(ss.done, ss.nextGrain, b->sounds[ss.sfxIndex].grains.size())) return false;
        } else if (ss.nch < 1 || ss.nch > 2) {
            return false;
        }
        for (int i = 0; i < nv; ++i) {
            const int vi = ss.voice[size_t(i)];
            if (vi >= kMaxVoices - kHostVoices || !want.voices[size_t(vi)].used || owned[size_t(vi)]++) return false;
            if (ss.kind == 2 && (want.voices[size_t(vi)].srcKind != 2 || want.voices[size_t(vi)].srcId != u32(2 * s + i))) return false;
        }
        if (ss.kind == 1)
            for (int i = 0; i < ss.nChildren; ++i) {
                const int c = ss.child[size_t(i)];
                if (c < 0 || c >= kMaxSounds - kHostSounds || want.sounds[size_t(c)].parent != s || !self(self, c, depth + 1)) return false;
            }
        return true;
    };
    std::array<u8, kMaxSounds> isRoot{};
    for (u32 i = 0; i < want.nRoots; ++i) {
        const int s = want.root[i];
        if (s >= kMaxSounds - kHostSounds || isRoot[size_t(s)]++ || want.sounds[size_t(s)].parent != -1 || !visit(visit, s, 0)) return false;
    }
    for (int s = 0; s < kMaxSounds; ++s)   // no sound outside the roots and their children
        if ((want.sounds[size_t(s)].kind != 0) != (reached[size_t(s)] != 0)) return false;
    for (int i = 0; i < kMaxVoices; ++i)   // no voice without an owner
        if (want.voices[size_t(i)].used != owned[size_t(i)]) return false;
    return true;
}

inline void Engine::loadState(rollback::Reader &r) {
    // everything is read and checked first and applied only once the whole piece is known good: a snapshot that doesn't fit (a bank the
    // engine no longer has, cut short, values the engine can't run) leaves the engine as it was
    const u32 tag = r.pod<u32>(), size = r.pod<u32>();
    if (!r.ok || tag != kStateTag || size != sizeof(EngineState)) { r.ok = false; return; }   // another version's state
    if (!restoreBuf_) restoreBuf_ = std::make_unique<EngineState>();
    EngineState *want = restoreBuf_.get();
    r.bytes(want, sizeof *want);
    std::array<rollback::Blob, 2 * kMaxSounds> blobs{};
    std::array<StreamName, kMaxSounds> names{};
    for (int s = 0; s < kMaxSounds && r.ok; ++s)
        if (want->sounds[size_t(s)].kind == 2 && want->sounds[size_t(s)].nch <= 2) {
            names[size_t(s)] = r.pod<StreamName>();
            for (int c = 0; c < want->sounds[size_t(s)].nch; ++c) blobs[size_t(2 * s + c)] = r.blob();
        }
    if (!r.ok) return;
    // Each stream's name is checked, whether its samples came or not (this PC saves it again, for the next joiner): one of the header's
    // ranges, of the stream's channels and of its samples' size. A stream comes with the samples of all its channels or of none
    std::vector<int> named;   // the streams that came without their samples (a drop-in state names them)
    for (int s = 0; s < kMaxSounds; ++s) {
        const SoundState &ss = want->sounds[size_t(s)];
        if (ss.kind != 2 || ss.nch == 0 || ss.nch > 2) continue;
        const StreamName &n = names[size_t(s)];
        const bool given = blobs[size_t(2 * s)] != nullptr;
        if (ss.nch == 2 && (blobs[size_t(2 * s + 1)] != nullptr) != given) { r.ok = false; return; }
        if (n.lsn != 0 && (n.nch != ss.nch || !streamInRange(n.start, n.perCh, n.inter, n.nch) || !placeOnDisc(n))) { r.ok = false; return; }
        if (given) {
            for (u32 c = 0; c < ss.nch && n.lsn != 0; ++c)
                if (blobs[size_t(2 * s + int(c))]->size() != n.perCh) { r.ok = false; return; }
            continue;
        }
        if (n.lsn == 0) { r.ok = false; return; }
        named.push_back(s);
    }
    // a named stream gets this PC's own load of that place: the one it has (a second restore, a rollback while it loads) or a new one,
    // queued once the state is known good. Its values come with the state: nothing is read here, on the game's thread. The new loads'
    // total is known, and held to kMaxNamedLoadBytes, before any of them is made
    std::vector<StreamName> fresh;
    uint64_t newBytes = 0;   // what the new loads will read from the disc (fillStream), never less than what they keep
    for (int s : named) {
        const StreamName &n = names[size_t(s)];
        if (std::any_of(loads_.begin(), loads_.end(), [&](const auto &l) { return samePlace(l->place(), n); })) continue;
        if (std::any_of(fresh.begin(), fresh.end(), [&](const StreamName &f) { return samePlace(f, n); })) continue;
        newBytes += uint64_t(readSectors(n)) * 2048u;
        if (newBytes > kMaxNamedLoadBytes) { r.ok = false; return; }
        fresh.push_back(n);
    }
    std::vector<std::shared_ptr<StreamLoad>> newLoads;
    for (const StreamName &n : fresh) {
        auto load = std::make_shared<StreamLoad>();
        load->lsn = n.lsn; load->start = n.start; load->perCh = n.perCh; load->inter = n.inter; load->nch = n.nch;
        load->read = reader_;
        load->music = size_t(n.perCh) * n.nch >= kMusicBytes;
        for (u32 c = 0; c < n.nch; ++c) load->bytes[c] = std::make_shared<std::vector<u8>>(n.perCh, u8(0));
        newLoads.push_back(std::move(load));
    }
    for (int s : named) {
        const StreamName &n = names[size_t(s)];
        std::shared_ptr<StreamLoad> load;
        for (const auto &l : loads_)
            if (samePlace(l->place(), n)) load = l;
        for (const auto &l : newLoads)
            if (samePlace(l->place(), n)) load = l;
        for (u32 c = 0; c < n.nch; ++c) blobs[size_t(2 * s + int(c))] = load->bytes[c];
    }
    // the banks the snapshot had loaded: the ones loaded now, or the ones the game unloaded since
    std::array<std::shared_ptr<Bank>, kBankSlots> bankAt;
    std::array<u32, kBankSlots> handleAt{};
    std::array<u32, kBankSlots> lsnAt{};
    std::vector<size_t> fromRetired;
    for (int i = 0; i < kGameBanks; ++i) {
        const u32 h = want->bankHandle[size_t(i)];
        if (!h) continue;
        if (slots_[size_t(i)].handle == h) {
            bankAt[size_t(i)] = slots_[size_t(i)].bank, lsnAt[size_t(i)] = slots_[size_t(i)].lsn;
        } else {
            size_t k = 0;
            while (k < retired_.size() && retired_[k].handle != h) ++k;
            if (h < kGameBankBase || k == retired_.size()) { r.ok = false; return; }
            bankAt[size_t(i)] = retired_[k].bank, lsnAt[size_t(i)] = retired_[k].lsn;
            fromRetired.push_back(k);
        }
        handleAt[size_t(i)] = h;
    }
    for (int i = kGameBanks; i < kBankSlots; ++i) bankAt[size_t(i)] = slots_[size_t(i)].bank, handleAt[size_t(i)] = slots_[size_t(i)].handle;
    if (!valid(*want, bankAt, handleAt, blobs)) { r.ok = false; return; }
    // apply: the game banks loaded now and not in the snapshot are kept as unloaded ones
    std::vector<Retired> retired;
    for (int i = 0; i < kGameBanks; ++i)
        if (slots_[size_t(i)].handle && slots_[size_t(i)].handle != handleAt[size_t(i)])
            retired.push_back({slots_[size_t(i)].handle, slots_[size_t(i)].lsn, frames_, std::move(slots_[size_t(i)].bank)});
    std::sort(fromRetired.begin(), fromRetired.end(), std::greater<size_t>());
    for (size_t k : fromRetired) retired_.erase(retired_.begin() + ptrdiff_t(k));
    retired_.insert(retired_.end(), std::make_move_iterator(retired.begin()), std::make_move_iterator(retired.end()));
    for (int i = 0; i < kGameBanks; ++i) slots_[size_t(i)] = {handleAt[size_t(i)], lsnAt[size_t(i)], std::move(bankAt[size_t(i)])};
    for (int i = kMaxSounds - kHostSounds; i < kMaxSounds; ++i) want->sounds[size_t(i)] = st_.sounds[size_t(i)];   // the port's own sounds play on
    for (int i = kMaxVoices - kHostVoices; i < kMaxVoices; ++i) want->voices[size_t(i)] = st_.voices[size_t(i)];
    for (int i = kGameBanks; i < kBankSlots; ++i)   // the port's own banks keep their cycles; a mod bank's are the game's, from the snapshot
        if (!slots_[size_t(i)].game) want->cycle[size_t(i)] = st_.cycle[size_t(i)];
    st_ = *want;
    for (int s = 0; s < kMaxSounds; ++s) {
        streamData_[size_t(2 * s)] = std::move(blobs[size_t(2 * s)]);
        streamData_[size_t(2 * s + 1)] = std::move(blobs[size_t(2 * s + 1)]);
        streamName_[size_t(s)] = names[size_t(s)];
    }
    for (const auto &l : loads_)   // a held load parked at its release that this state plays again: it loads after all
        if (l->parked && played(*l)) unpark(l);
    for (auto &load : newLoads) {
        makeRoom();
        loads_.insert(loads_.begin(), load);
        {
            std::lock_guard<std::mutex> lg(loadM_);
            loadQueue_.push_back(std::move(load));
            if (!loadThread_.joinable()) loadThread_ = std::thread([this] { loaderMain(); });
        }
        loadCv_.notify_all();
    }
    for (int i = 0; i < kMaxVoices - kHostVoices; ++i) {   // the port's own voices keep their samples
        const VoiceState &v = st_.voices[size_t(i)];
        voiceData_[size_t(i)] = nullptr;
        if (!v.used) continue;
        if (v.srcKind == 1) voiceData_[size_t(i)] = bank(v.srcId)->samples.data();
        else if (v.srcKind == 2) { voiceData_[size_t(i)] = streamData_[v.srcId]->data(); rebuildHistory(i); }
    }
    voiceHigh_ = 0;
    for (int i = 0; i < kMaxVoices; ++i)
        if (st_.voices[size_t(i)].used) voiceHigh_ = i + 1;
    // the voices' volumes are not in the state: they follow the state and this PC's volume now
    for (u32 i = 0; i < st_.nRoots; ++i) restoreVolumes(st_.root[i]);
}

}  // namespace wotm::snd

// Output via raylib: only when raylib has already been included (sndplay.cpp records to a file without it)
#ifdef RAYLIB_H
#include "wotm_snd_web.hpp"
#include "wotm_lazydevice.hpp"
namespace wotm::snd {
inline bool Engine::startOutput() {
#ifdef __EMSCRIPTEN__
    if (web::startWorklet(*this)) return true;   // the browser plays it on the audio thread; raylib's audio is the fallback
#endif
    return startRaylibOutput();
}
#ifdef __EMSCRIPTEN__
// miniaudio (raylib's audio) resumes its AudioContext only on a click or touchend that comes after the device was made, and the device is
// made lazily, so a keyboard or pad player never gives it one (Safari then keeps it suspended): the first key, pointer or touch resumes it too
EM_JS(void, wotm_snd_resume_raylib_device_on_input, (), {
    const resume = () => {
        const m = window.miniaudio;
        if (m) for (const d of m.devices) if (d && d.webaudio && d.state === m.device_state.started && d.webaudio.state !== 'running' && d.webaudio.state !== 'closed') d.webaudio.resume().catch(() => {});
    };
    if (!Module.wotmRaylibResume) for (const type of ['pointerdown', 'keydown', 'touchend']) document.addEventListener(type, () => Module.wotmRaylibResume(), { passive: true });
    Module.wotmRaylibResume = resume;
    resume();
});
// raylib's audio is opened on the page's main thread (the game runs on a worker, which has no AudioContext)
inline void openRaylibDeviceOnMainThread() { InitAudioDevice(); wotm_snd_resume_raylib_device_on_input(); }
#endif
// raylib's audio device, opened the first time something needs it: the narrator's MP3s, or the engine's output when the browser has no
// worklet. In the browser it is not opened at startup (the PS2Recomp seam leaves it) because a ScriptProcessorNode that nothing plays still
// costs the main thread a callback every 21 ms.
inline bool ensureAudioDevice() {
    static lazydevice::Lazy device(
        [] {
#ifdef __EMSCRIPTEN__
            emscripten_sync_run_in_main_runtime_thread(EM_FUNC_SIG_V, openRaylibDeviceOnMainThread);
#else
            InitAudioDevice();
#endif
            if (const char *m = std::getenv("WOTM_MUTE"); m && m[0] == '1' && IsAudioDeviceReady())   // test runs make no sound
                SetMasterVolume(0.0f);
            return IsAudioDeviceReady();
        },
        [] { return IsAudioDeviceReady(); });
    return device.ensure();
}
inline bool Engine::startRaylibOutput() {
    if (!ensureAudioDevice()) return false;
    static AudioStream stream{};
    SetAudioStreamBufferSizeDefault(1024);   // ~21 ms
    stream = LoadAudioStream(kRate, 16, 2);
    if (!IsAudioStreamValid(stream)) return false;
    SetAudioStreamCallback(stream, [](void *buf, unsigned int frames) { Engine::get().mix(static_cast<s16 *>(buf), frames); });
    PlayAudioStream(stream);
    return true;
}
}  // namespace wotm::snd
#endif
