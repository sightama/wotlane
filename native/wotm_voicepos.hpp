// ABOUTME: Read-only view of where the monsters and the camera are, for the page's proximity voice chat: each slot's world position
// ABOUTME: and the local view's camera, read from guest RAM after each game frame and published for the page (wotm_web_voice).
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "wotm_bigfight.hpp"
#include "wotm_interp.hpp"
#include "wotm_matchresult.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace wotm::voicepos
{
constexpr int kSlots = matchresult::kMaxSeats;   // monster slots, in MATCH seat order (players first): every seat of a world
constexpr uint32_t kCs = 0xC, kCsPos = 0x10;          // Monster: its _cs pointer; _cs: the world position (x, y, z)
constexpr uint32_t kBodyHeight = 0xB4, kHeightAboveCog = 0xB8;   // Monster: its height is their sum (Monster::getHeight, ungrown)

struct Frame
{
    int count = 0;             // monster slots in the fight, 0 outside a play session
    bool has[kSlots] = {};     // the slot's monster has a position
    float pos[kSlots][3] = {};
    float height[kSlots] = {};   // the slot's monster height in world units (the scale of the radii), 0 when unknown
    GameCamera cam;            // the local view's camera
    float right[3] = {};       // the screen's right in the world (screenRight), what left and right of the voices follow; 0 when unknown
};

inline float bitsToFloat(uint32_t bits)
{
    float v;
    static_assert(sizeof v == sizeof bits);
    std::memcpy(&v, &bits, 4);
    return v;
}

// The screen's right as a world direction, from the game's world-to-screen matrix at `matrix` (row 0 is 384 * right + 2048 * forward,
// readGameCamera) and the camera's unit forward: row 0 without its forward part, normalized. Reading it from the matrix keeps left and
// right true whichever way the game's axes turn. False (and `out` untouched) when the row has no right part
template <class R> bool screenRight(const R &ram, uint32_t matrix, const float fwd[3], float out[3])
{
    if (!ram.ok(matrix, 12))
        return false;
    float r0[3], d = 0.f;
    for (int i = 0; i < 3; ++i)
    {
        r0[i] = bitsToFloat(ram.u32(matrix + 4 * uint32_t(i)));
        d += r0[i] * fwd[i];
    }
    float n = 0.f;
    for (int i = 0; i < 3; ++i)
    {
        r0[i] -= d * fwd[i];
        n += r0[i] * r0[i];
    }
    if (!(n > 1.f))   // 384 when healthy; NaN fails too
        return false;
    n = std::sqrt(n);
    for (int i = 0; i < 3; ++i)
        out[i] = r0[i] / n;
    return true;
}

// `R` is wotm::Ram (u32, f32, ok); `cam` is the local view's camera (readGameCamera). Pointers are KSEG-masked like the game's own code.
// Slot i of the cells is seat i: its monster's slot in a game of `players` players (wotm::seats::slotOfSeat; the AIs from slot 4)
template <class R> Frame read(const R &ram, const GameCamera &cam, int players = 4)
{
    Frame f;
    f.cam = cam;
    if (ram.u32(matchresult::kInSession) == 0)
        return f;
    const uint32_t n = ram.u32(matchresult::kNumMonsters);
    f.count = int(n < uint32_t(kSlots) ? n : uint32_t(kSlots));
    for (int i = 0; i < f.count; ++i)
    {
        const uint32_t slot = uint32_t(seats::slotOfSeat(i, players));   // past slot 15 on the past-16 table (a big-map world)
        const uint32_t m = ram.u32(bigfight::monsterEntryAddr(matchresult::kGame, slot)) & 0x1FFFFFFFu;
        if (!m || !ram.ok(m + kCs))
            continue;
        if (ram.ok(m + kHeightAboveCog))
            f.height[i] = bitsToFloat(ram.u32(m + kBodyHeight)) + bitsToFloat(ram.u32(m + kHeightAboveCog));
        const uint32_t cs = ram.u32(m + kCs) & 0x1FFFFFFFu;
        if (!cs || !ram.ok(cs + kCsPos, 12))
            continue;
        f.has[i] = true;
        for (int k = 0; k < 3; ++k)
            f.pos[i][k] = bitsToFloat(ram.u32(cs + kCsPos + 4 * uint32_t(k)));
    }
    return f;
}

// The cells the page reads (wotm_web_voice): a sequence number (odd while a frame is written), the slot count, per slot whether it
// has a position and its x, y, z, then the camera (ok, position, forward, up), the screen's right and each slot's monster height
constexpr int kSeq = 0, kCount = 1, kHas = 2, kPos = kHas + kSlots, kCamOk = kPos + 3 * kSlots, kCamPos = kCamOk + 1,
              kCamFwd = kCamPos + 3, kCamUp = kCamFwd + 3, kCamRight = kCamUp + 3, kHeight = kCamRight + 3, kCells = kHeight + kSlots;

inline std::atomic<float> &cell(int i)
{
    static std::atomic<float> cells[kCells];
    return cells[i];
}

inline void publish(const Frame &f)
{
    cell(kSeq) = cell(kSeq).load() + 1.f;   // odd: being written (only the game's thread writes)
    cell(kCount) = float(f.count);
    for (int i = 0; i < kSlots; ++i)
    {
        cell(kHas + i) = f.has[i] ? 1.f : 0.f;
        cell(kHeight + i) = f.height[i];
        for (int k = 0; k < 3; ++k)
            cell(kPos + 3 * i + k) = f.pos[i][k];
    }
    cell(kCamOk) = f.cam.ok ? 1.f : 0.f;
    for (int k = 0; k < 3; ++k)
    {
        cell(kCamPos + k) = f.cam.pos[k];
        cell(kCamFwd + k) = f.cam.fwd[k];
        cell(kCamUp + k) = f.cam.up[k];
        cell(kCamRight + k) = f.right[k];
    }
    // even again: a read that saw the same even number before and after is one frame's. A float holds every integer up to 2^24
    // exactly; past it (77 hours of frames) the count starts over
    const float next = cell(kSeq).load() + 1.f;
    cell(kSeq) = next >= 16777216.f ? 0.f : next;
}
}

#ifdef __EMSCRIPTEN__
// called by the page (web/voice_space.js readPositions): one cell of the last published frame, 0 for an index outside them
extern "C" EMSCRIPTEN_KEEPALIVE inline double wotm_web_voice(int which)
{
    return which >= 0 && which < wotm::voicepos::kCells ? wotm::voicepos::cell(which).load() : 0;
}
#endif
