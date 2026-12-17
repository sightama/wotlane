// ABOUTME: Fights with more than 8 monsters (up to 16): room past the retail tables that stop the engine at 12, 13 and 15 monsters,
// ABOUTME: as pure functions over guest RAM (the hooks are in runtime/wotm_bigfight.inc; docs/investigacoes/2026-12-05/scale-measurements).
#pragma once

#include "wotm_bigmap.hpp"
#include "wotm_guestmem.hpp"
#include "net/wotm_monsters.hpp"   // costumes on the disc per monster (modeCostumeProblem)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace wotm::bigfight
{
// Every table here is used only in a fight with more than 8 monsters, so an 8-monster fight runs the retail code on the retail RAM.
inline bool big(int monsters) { return monsters > 8; }

// AIs live in TheGame::m_monsters[4..15] (12 of them) and players in [0..3]: with p players the fight holds p + 12 monsters.
inline int maxMonsters(int players) { return wotm_monsters::maxInFight(players); }

inline uint32_t rd32(const uint8_t *ram, uint32_t a) { uint32_t v; std::memcpy(&v, ram + a, 4); return v; }
inline uint16_t rd16(const uint8_t *ram, uint32_t a) { uint16_t v; std::memcpy(&v, ram + a, 2); return v; }
// guest pointers from the game's registers, folded into the runtime's RAM (as wotm_stagemap's rd32 does)
constexpr uint32_t kRamMask = guestmem::kRamMask;

// One page under the map creator's 4 MB reserve (wotm_stagemap.hpp kReserve = 0x3BFF000): above every load (16 monsters end near
// 0x3200000) and below anything a map writes.
constexpr uint32_t kBase = 0x3BFE000u;
constexpr uint32_t kTablesEnd = kBase + 0x1000u;   // the tables' page ends here
constexpr uint32_t kMarker = 0x46474942u;   // "BIGF": the file table is the one in use (the drawing reads it, wotm_native.hpp)
// In a runtime with RAM past the 64 MB layout (the server's copy, 128 MB), a file whose load starts less than this under kBase goes
// above the layout instead: more than the largest file a fight loads above 32 MB (FINAL0.NGP, 2.54 MB)
constexpr uint32_t kSpillMargin = 0x400000u;

// ---- Slots 16 to 29 (past-16, docs/investigacoes/2026-12-06/past-16/README.md section 8): TheGame holds 16 Monsters inline and 16
// words in each of m_monsters and m_slotInteractive. The translated game moves slot 16 to 29 onto this table at its remap sites
// (config/d8_sites.csv), whose windows tools/d8_sites.py computes from the three addresses and the count below (it reads them from this file, so
// keep them literal). Only the 128 MB server copy has RAM here; a 64 MB build never forms a slot past 15.
constexpr uint32_t kSlotStride = 0x11190u;   // sizeof(Monster)
constexpr uint32_t kExtraSlots = 0x7EF0000u;          // 14 Monsters
constexpr uint32_t kExtraMonsters = 0x7FDF5E0u;       // m_monsters[16..29]
constexpr uint32_t kExtraInteractives = 0x7FDF618u;   // m_slotInteractive[16..29]
constexpr uint32_t kRetailSlots = 16u;
constexpr uint32_t kExtraSlotCount = 14u;
constexpr uint32_t kMaxSlots = kRetailSlots + kExtraSlotCount;
// One entry per slot, each set to v (a per-slot table whose unset value is not 0)
template <typename T>
constexpr std::array<T, kMaxSlots> perSlot(T v)
{
    std::array<T, kMaxSlots> a{};
    for (T &e : a)
        e = v;
    return a;
}
constexpr uint32_t kExtraTableEnd = kExtraInteractives + 4u * kExtraSlotCount;   // 0x7FDF650
constexpr uint32_t kExtraTablePageEnd = (kExtraTableEnd + 0xFFFu) & ~0xFFFu;     // 0x7FE0000
// Widened EnemyInfo::s_info[30][29] (0x30 bytes each) right after kExtraTablePageEnd in 128 MB RAM (past-16 fights only)
constexpr uint32_t kEnemyInfoWide = kExtraTablePageEnd;                           // 0x7FE0000
constexpr uint32_t kEnemyInfoStride = 0x30u;
constexpr uint32_t kEnemyInfoCols = kMaxSlots - 1u;                               // 29
constexpr uint32_t kEnemyInfoRowLen = kEnemyInfoCols * kEnemyInfoStride;          // 0x570
constexpr uint32_t kEnemyInfoWideBytes = kMaxSlots * kEnemyInfoRowLen;            // 0xA320
constexpr uint32_t kEnemyInfoWideEnd = kEnemyInfoWide + kEnemyInfoWideBytes;      // 0x7FEA320
// Widened LevelPickups::s_highlightPickup[16..29] right after EnemyInfoWide (past-16 fights only; avoids retail s_activeList at 0x2AECA0)
constexpr uint32_t kRetailHighlights = 0x2AEC60u;
constexpr uint32_t kExtraHighlights = kEnemyInfoWideEnd;                          // 0x7FEA320
constexpr uint32_t kExtraHighlightsEnd = kExtraHighlights + 4u * kExtraSlotCount; // 0x7FEA358
constexpr uint32_t kPast16ActiveEnd = kExtraHighlightsEnd;                        // 0x7FEA358: nothing past here is written
constexpr uint32_t kPast16TablePageEnd = (kPast16ActiveEnd + 0xFFFu) & ~0xFFFu;   // 0x7FEB000
// Lowest byte of d8_sites.py's downward-step window below the table (k = 0: kExtraSlots - kSlotStride - 0xB80)
constexpr uint32_t kExtraWindowLo = kExtraSlots - kSlotStride - 0xB80u;           // 0x7EDE2F0
// Spilled files stay under this: under the global memory stack's big-map pool (wotm_bigmap.hpp kMemPool, 0x6D00000, 1 MB), under the
// level patch's big arena (wotm_levelpatch.hpp kBigArena, 0x6E00000, 16 MB up to the
// super map tables), under the super map tables (wotm_bigmap.hpp, 0x7E00000) and under the downward-step window, whichever is
// lowest. Always, gate or not, so where a file lands never depends on the stage
constexpr uint32_t kSpillLimit = std::min({bigmap::kMemPool, levelpatch::kBigArena, bigmap::kBase, kExtraWindowLo & ~0xFFFu});
static_assert(bigmap::kMemPool + bigmap::kMemPoolBytes <= levelpatch::kBigArena, "the memory stack's pool sits under the big arena");
static_assert(kExtraMonsters == kExtraSlots + kExtraSlotCount * kSlotStride &&
              kExtraInteractives == kExtraMonsters + 4u * kExtraSlotCount, "the table is packed");
static_assert(kPast16TablePageEnd <= 0x8000000u && kExtraSlots >= guestmem::kLayoutTop, "inside the 128 MB above the layout");
static_assert(kSpillLimit > guestmem::kLayoutTop && bigmap::kEnd <= kExtraWindowLo, "spill cap and the super map tables sit below the downward-step window");

// Upper bound on files spilled above the 64 MB layout: under kSpillLimit (the super map tables, then the extra table and its one-slot downward-step window)
// in a runtime with >64 MB RAM; unchanged (ramSize) in a 64 MB runtime.
inline constexpr uint32_t spillCap(uint32_t ramSize)
{
    return ramSize > guestmem::kLayoutTop ? std::min<uint32_t>(ramSize, kSpillLimit) : ramSize;
}

inline uint32_t slotAddr(uint32_t game, uint32_t i)
{
    return i < kRetailSlots ? game + 0xB80u + i * kSlotStride : kExtraSlots + (i - kRetailSlots) * kSlotStride;
}
// Maps a Monster guest pointer `m` to its slot index (0..numSlots-1), or -1 if it is not one of TheGame's slots
inline int slotOfAddr(uint32_t game, uint32_t m, uint32_t numSlots, bool past16)
{
    m &= 0x1FFFFFFFu;
    const uint32_t cap = std::min<uint32_t>(numSlots, past16 ? kMaxSlots : kRetailSlots);
    const uint32_t retailN = std::min<uint32_t>(cap, kRetailSlots);
    const uint32_t retailBase = game + 0xB80u;
    if (m >= retailBase && m < retailBase + retailN * kSlotStride && (m - retailBase) % kSlotStride == 0u)
        return static_cast<int>((m - retailBase) / kSlotStride);
    if (past16 && cap > kRetailSlots)
    {
        const uint32_t extraN = cap - kRetailSlots;
        if (m >= kExtraSlots && m < kExtraSlots + extraN * kSlotStride && (m - kExtraSlots) % kSlotStride == 0u)
            return static_cast<int>(kRetailSlots + (m - kExtraSlots) / kSlotStride);
    }
    return -1;
}
inline uint32_t monsterEntryAddr(uint32_t game, uint32_t i)
{
    return i < kRetailSlots ? game + 0x120380u + 4u * i : kExtraMonsters + 4u * (i - kRetailSlots);
}
inline uint32_t interactiveEntryAddr(uint32_t game, uint32_t i)
{
    return i < kRetailSlots ? game + 0x1203FCu + 4u * i : kExtraInteractives + 4u * (i - kRetailSlots);
}
inline void clearExtraArrays(uint8_t *ram)
{
    guestmem::fill(ram, kExtraMonsters, 0, 4u * kExtraSlotCount);
    guestmem::fill(ram, kExtraInteractives, 0, 4u * kExtraSlotCount);
}
// Hard cap on TheGame::AddMonster when g_wotmSlotsPast16 is active: never form a slot past kMaxSlots (30)
inline bool canAddMonster(uint32_t numSlots, bool past16)
{
    return !past16 || numSlots < kMaxSlots;
}

// Shell::LoadLevelFiles -> initProgressBar(n): the load bar's five phase arrays hold 20 floats each (0x7B2E98..0x7B3028, then their
// counts), and initProgressBar writes 2n, n + 1 and n + 10 of them with no bound. The collision grid's node pool starts at 0x7B3050,
// so with n = 21 the last phase overwrites the pool's first link and the grid loses its free list: no _cs goes into the grid again
// and no attack finds a monster. In a past-16 fight the bar is built for 10 files, the most every phase holds.
constexpr uint32_t kProgressBarPhase4 = 0x7B2FD8u;
constexpr uint32_t kProgressBarCounts = 0x7B3028u;   // the five phase counts, right after phase 4's 20 floats
constexpr uint32_t kColGridNodePool = 0x7B3050u;
constexpr int kMaxProgressBarFiles = 10;
inline int progressBarFiles(int n, bool past16) { return past16 && n > kMaxProgressBarFiles ? kMaxProgressBarFiles : n; }
// initProgressBar's $a0 as the hook passes it on: clamped only at the function's entry (pc == entry) while past-16 is armed
inline int32_t progressBarArg(uint32_t pc, uint32_t entry, bool armed, int32_t a0)
{
    return armed && pc == entry ? progressBarFiles(a0, true) : a0;
}

// Gate for g_wotmSlotsPast16 (WOTM_PAST16=1): only valid in a 128 MB runtime with constructed extra slots, armed at match setup when
// the fight writes past index 15 of m_slots (monsters > 16) or m_monsters (AIs > 12, via needsPast16) and every active per-monster
// table can hold the count, turned on at InitBeforeDbLoad on the game thread before slot 0 forms, and cleared on fight teardown
// (resetShellSoundFlags) while keeping armed so retail retries/rematches re-activate it until the next setFight.
struct Past16Gate
{
    static constexpr int kCostumeAiCap = int(kMaxSlots) - 1;   // 29 AI-path entries (Past16Costumes)
    uint32_t ramSize = 0x4000000u;
    bool constructed = false;
    bool armed = false;
    bool active = false;

    static bool hasRam(uint32_t bytes) { return bytes > guestmem::kLayoutTop && kPast16TablePageEnd <= bytes; }

    // Maximum monsters every active table outside TheGame can hold for `players` human game slots (1..4).
    // Without widened tables (or without WOTM_PAST16=1 / 128 MB RAM), stays at maxMonsters(players) (<= 16).
    // With widened tables, AIs live at m_monsters[4 + ai] and the remapped entries end at m_monsters[29], so at most kMaxPast16Ais
    // (26) AIs: players + 26 (27 to 30). Past16Costumes' 29 AI-path entries hold that count with split4's load-path extra players.
    static constexpr int kMaxPast16Ais = int(kMaxSlots) - 4;
    static int tableCap(int players, uint32_t bytes, bool flagRequested, bool widenedTables)
    {
        const int p = players < 1 ? 1 : players > 4 ? 4 : players;
        if (!flagRequested || !hasRam(bytes) || !widenedTables)
            return maxMonsters(p);
        const int loadExtra = p >= 3 ? p - 2 : 0;
        const int maxAis = std::min(kCostumeAiCap - loadExtra, kMaxPast16Ais);
        return std::min<int>(p + maxAis, int(kMaxSlots));
    }

    // True when the fight writes past index 15 of either m_slots[0..15] (monsters > 16) or m_monsters[0..15] (AIs live at
    // m_monsters[4 + i], so more than 12 AIs write m_monsters[16+] even when total monsters <= 16).
    static bool needsPast16(int monsters, int players)
    {
        const int p = players < 1 ? 1 : players > 4 ? 4 : players;
        const int ais = monsters - p;
        return monsters > int(kRetailSlots) || (4 + ais) > int(kRetailSlots);
    }

    // Validate an upcoming fight at match setup. Returns false if the fight writes past index 15 of m_slots or m_monsters
    // and the extra table cannot be used safely.
    bool arm(int monsters, int players, bool flagRequested, bool widenedTables)
    {
        if (!needsPast16(monsters, players))
        {
            armed = false;
            return true;
        }
        const int cap = tableCap(players, ramSize, flagRequested, widenedTables);
        if (!flagRequested || !hasRam(ramSize) || !constructed || monsters > cap)
        {
            armed = false;
            return false;
        }
        armed = true;
        return true;
    }

    // Game thread, entry of TheGame::InitBeforeDbLoad (before slot 0 forms)
    bool onInitBeforeDbLoad()
    {
        active = armed && constructed && hasRam(ramSize);
        return active;
    }

    // Game thread, after fight teardown (ShellSound::resetShellSoundFlags): clears active (g_wotmSlotsPast16) while keeping
    // armed so the retail restart/rematch path (finishedMultPlayBattleLevel -> ps2_main -> InitBeforeDbLoad without setFight)
    // re-activates it; the next setFight decides armed again.
    bool onTeardown()
    {
        active = false;
        return active;
    }
};

// Widened EnemyInfo::s_info[30][29] in guest RAM (0x7FE0000..0x7FEA320) for past-16 fights. Every guest caller of
// EnemyInfo::getInfo receives a real guest RAM pointer inside this table for every distinct pair i != j (infoAddr returns 0 on
// row == col or out-of-range); all 9 functions that compute the table's base run on it while g_wotmSlotsPast16 is set.
struct EnemyInfoWide
{
    enum ClosestMode { kDist3D, kDist2D, kWithLos };

    static float rdf(const uint8_t *ram, uint32_t a)
    {
        float v;
        std::memcpy(&v, ram + a, 4);
        return v;
    }
    static void wrf(uint8_t *ram, uint32_t a, float v) { guestmem::put<float>(ram, a, v); }

    // Returns 0 on out-of-range or self-index (row == col); every EnemyInfo user guards m != self before lookup.
    static uint32_t infoAddr(uint32_t row, uint32_t col)
    {
        if (row >= kMaxSlots || col >= kMaxSlots || row == col)
            return 0u;
        return kEnemyInfoWide + row * kEnemyInfoRowLen + kEnemyInfoStride * (col > row ? col - 1u : col);
    }

    // Mirrors retail EnemyInfo::init (0x1311B0) and also sets +0x10 (dist2D) to initDistBits so 2D queries before the first
    // update never treat unpopulated entries as distance 0.
    static void initTable(uint8_t *ram, uint32_t initDistBits)
    {
        guestmem::fill(ram, kEnemyInfoWide, 0, kEnemyInfoWideBytes);
        for (uint32_t row = 0; row < kMaxSlots; ++row)
            for (uint32_t col = 0; col < kEnemyInfoCols; ++col)
            {
                const uint32_t p = kEnemyInfoWide + row * kEnemyInfoRowLen + col * kEnemyInfoStride;
                guestmem::put<uint32_t>(ram, p + 0x00u, initDistBits);
                guestmem::put<uint32_t>(ram, p + 0x04u, initDistBits);
                guestmem::put<uint32_t>(ram, p + 0x08u, initDistBits);
                guestmem::put<uint32_t>(ram, p + 0x0Cu, initDistBits);
                guestmem::put<uint32_t>(ram, p + 0x10u, initDistBits);
                guestmem::put<uint32_t>(ram, p + 0x14u, 0x3F800000u);   // 1.0f
                guestmem::put<uint32_t>(ram, p + 0x18u, 0x3F800000u);
                guestmem::put<uint32_t>(ram, p + 0x1Cu, 0x3F800000u);
                guestmem::put<uint32_t>(ram, p + 0x20u, 0u);            // los
            }
    }

    // Updates delta, dist, dist2D, dot, dot2D, and facingDot for unordered pair (slotA, slotB)
    static void updatePairMath(uint8_t *ram, uint32_t slotA, uint32_t slotB, uint32_t mA, uint32_t mB)
    {
        const uint32_t infoAB = infoAddr(slotA, slotB), infoBA = infoAddr(slotB, slotA);
        if (!infoAB || !infoBA)
            return;
        const float dx = rdf(ram, mB + 0x3E30u) - rdf(ram, mA + 0x3E30u);
        const float dy = rdf(ram, mB + 0x3E34u) - rdf(ram, mA + 0x3E34u);
        const float dz = rdf(ram, mB + 0x3E38u) - rdf(ram, mA + 0x3E38u);
        wrf(ram, infoAB + 0x00u, dx);
        wrf(ram, infoAB + 0x04u, dy);
        wrf(ram, infoAB + 0x08u, dz);
        wrf(ram, infoBA + 0x00u, -dx);
        wrf(ram, infoBA + 0x04u, -dy);
        wrf(ram, infoBA + 0x08u, -dz);

        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float dist2D = std::sqrt(dx * dx + dy * dy);
        wrf(ram, infoAB + 0x0Cu, dist);
        wrf(ram, infoBA + 0x0Cu, dist);
        wrf(ram, infoAB + 0x10u, dist2D);
        wrf(ram, infoBA + 0x10u, dist2D);

        const uint32_t csA = rd32(ram, mA + 0xCu) & kRamMask;
        const uint32_t csB = rd32(ram, mB + 0xCu) & kRamMask;
        const float fax = rdf(ram, csA + 0x30u), fay = rdf(ram, csA + 0x34u), faz = rdf(ram, csA + 0x38u);
        const float fbx = rdf(ram, csB + 0x30u), fby = rdf(ram, csB + 0x34u), fbz = rdf(ram, csB + 0x38u);
        const float facing = fax * fbx + fay * fby + faz * fbz;
        wrf(ram, infoAB + 0x1Cu, facing);
        wrf(ram, infoBA + 0x1Cu, facing);

        // Guard zero-length denominators to 0 instead of INF/NaN (only possible if two monsters share exact coordinates)
        const float invDist = dist > 0.f ? 1.f / dist : 0.f;
        wrf(ram, infoAB + 0x14u, (fax * dx + fay * dy + faz * dz) * invDist);
        wrf(ram, infoBA + 0x14u, (fbx * (-dx) + fby * (-dy) + fbz * (-dz)) * invDist);

        const float invDist2D = dist2D > 0.f ? 1.f / dist2D : 0.f;
        const float lenA2 = std::sqrt(fax * fax + fay * fay);
        const float invA2 = lenA2 > 0.f ? 1.f / lenA2 : 0.f;
        wrf(ram, infoAB + 0x18u, (fax * invA2 * dx + fay * invA2 * dy) * invDist2D);
        const float lenB2 = std::sqrt(fbx * fbx + fby * fby);
        const float invB2 = lenB2 > 0.f ? 1.f / lenB2 : 0.f;
        wrf(ram, infoBA + 0x18u, (fbx * invB2 * (-dx) + fby * invB2 * (-dy)) * invDist2D);
    }

    static void advanceLosPair(uint32_t numSlots, uint32_t &losI, uint32_t &losJ)
    {
        ++losJ;
        if (losJ >= numSlots)
        {
            ++losI;
            if (losI + 1u < numSlots)
                losJ = losI + 1u;
            else
                losI = 0u, losJ = 1u;
        }
    }

    static uint32_t closestMonster(const uint8_t *ram, uint32_t game, uint32_t self, float maxDist, ClosestMode mode)
    {
        const uint32_t n = std::min<uint32_t>(rd32(ram, game + 0x1203D4u), kMaxSlots);
        const uint32_t selfNum = rd32(ram, self + 0x28u);
        const uint32_t target = rd32(ram, self + 0x68B4u);
        uint32_t best = 0u;
        for (uint32_t j = 0; j < n; ++j)
        {
            const uint32_t m = slotAddr(game, j);
            if (rd32(ram, m + 0x18u) == 0u || m == self || m == target)
                continue;
            const uint32_t e = infoAddr(selfNum, j);
            if (!e)
                continue;
            if (mode == kWithLos && rd32(ram, e + 0x20u) == 0u)
                continue;
            const float d = rdf(ram, e + (mode == kDist2D ? 0x10u : 0x0Cu));
            if (d < maxDist)
            {
                maxDist = d;
                best = m;
            }
        }
        return best;
    }

    static uint32_t closestToOrientation(const uint8_t *ram, uint32_t game, uint32_t self, float cosAngle, float maxDist)
    {
        const uint32_t n = std::min<uint32_t>(rd32(ram, game + 0x1203D4u), kMaxSlots);
        const uint32_t selfNum = rd32(ram, self + 0x28u);
        const uint32_t target = rd32(ram, self + 0x68B4u);
        uint32_t best = 0u;
        for (uint32_t j = 0; j < n; ++j)
        {
            const uint32_t m = slotAddr(game, j);
            if (rd32(ram, m + 0x18u) == 0u || m == self || m == target)
                continue;
            const uint32_t e = infoAddr(selfNum, j);
            if (!e)
                continue;
            const float dot = rdf(ram, e + 0x14u);
            if (cosAngle < dot)
            {
                const float d = rdf(ram, e + 0x0Cu);
                if (d < maxDist)
                {
                    cosAngle = dot;
                    maxDist = d;
                    best = m;
                }
            }
        }
        return best;
    }

    static uint32_t closestToPunchSearch(const uint8_t *ram, uint32_t game, uint32_t self, float cosHalfAngle, float maxDist, float reach,
                                         bool skipAi, bool unifiedView)
    {
        const uint32_t n = std::min<uint32_t>(rd32(ram, game + 0x1203D4u), kMaxSlots);
        const uint32_t selfNum = rd32(ram, self + 0x28u);
        const uint32_t target = rd32(ram, self + 0x68B4u);
        const uint32_t pin = rd32(ram, self + 0x6C04u);
        auto eligible = [&](uint32_t m) {
            const uint32_t pnum = rd32(ram, m + 0x18u);
            return pnum != 0u && m != self && ram[m + 0xE8u] == 0u && ram[m + 0xEFu] == 0u && m != target && !(skipAi && pnum == 2u);
        };
        uint32_t best = 0u;
        for (uint32_t j = 0; j < n; ++j)
        {
            const uint32_t m = slotAddr(game, j);
            if (!eligible(m))
                continue;
            const uint32_t e = infoAddr(selfNum, j);
            if (!e)
                continue;
            if (cosHalfAngle < rdf(ram, e + 0x14u) && rd32(ram, e + 0x20u) != 0u)
            {
                const float d = rdf(ram, e + 0x0Cu);
                if (d < reach)
                {
                    reach = d;
                    best = m;
                }
            }
        }
        if (best == 0u && unifiedView)
            for (uint32_t j = 0; j < n; ++j)
            {
                const uint32_t m = slotAddr(game, j);
                if (!eligible(m))
                    continue;
                const uint32_t e = infoAddr(selfNum, j);
                if (!e)
                    continue;
                const float d = rdf(ram, e + 0x0Cu);
                if (d < maxDist)
                {
                    maxDist = d;
                    best = m;
                }
            }
        if (pin != 0u && best != pin)
            return 0u;
        return best;
    }

    static uint32_t lookAtTargetSearch(const uint8_t *ram, uint32_t game, uint32_t self, float cosAngle, float bestDist)
    {
        const uint32_t n = std::min<uint32_t>(rd32(ram, game + 0x1203D4u), kMaxSlots);
        const uint32_t selfNum = rd32(ram, self + 0x28u);
        const uint32_t target = rd32(ram, self + 0x68B4u);
        uint32_t best = 0u;
        for (uint32_t j = 0; j < n; ++j)
        {
            const uint32_t m = slotAddr(game, j);
            if (rd32(ram, m + 0x18u) == 0u || m == self || m == target || (rd16(ram, m + 0x4u) & 6u) != 6u)
                continue;
            const uint32_t e = infoAddr(selfNum, j);
            if (!e)
                continue;
            const float dot = rdf(ram, e + 0x14u);
            if (cosAngle < dot && rd32(ram, e + 0x20u) != 0u)
            {
                const float d = rdf(ram, e + 0x0Cu);
                if (d < bestDist)
                {
                    cosAngle = dot;
                    bestDist = d;
                    best = m;
                }
            }
        }
        return best;
    }
};

// Ai::m_opponents holds 16 pointers null-terminated (followed at +0x44 by Ai::pad): keep at most the 15 nearest opponents.
constexpr size_t kMaxOpponents = 15u;

inline size_t selectNearestOpponents(const uint32_t *candidates, const float *distSq, size_t count, uint32_t out[16])
{
    if (count <= kMaxOpponents)
    {
        for (size_t i = 0; i < count; ++i)
            out[i] = candidates[i];
        out[count] = 0u;
        return count;
    }
    size_t idx[kMaxSlots];
    const size_t n = std::min<size_t>(count, kMaxSlots);
    for (size_t i = 0; i < n; ++i)
        idx[i] = i;
    std::stable_sort(idx, idx + n, [&](size_t a, size_t b) { return distSq[a] < distSq[b]; });
    std::sort(idx, idx + kMaxOpponents);   // keep the 15 nearest in retail slot order
    for (size_t i = 0; i < kMaxOpponents; ++i)
        out[i] = candidates[idx[i]];
    out[kMaxOpponents] = 0u;
    return kMaxOpponents;
}

// ---- Past-16 AI costumes: side table holding up to 29 AI-path entries (the gate's 26 AIs, plus split4's 2 extra players shifted
// onto the load path with 4 players = 28 entries). Replaces CostumeLend in past-16 fights so guest writes never reach
// m_mode (Shell +0x2C10), +0x2C14..+0x2C20, or SoundManager (+0x2C30).
struct Past16Costumes
{
    static constexpr int kMaxAiCostumes = int(kMaxSlots) - 1;   // 29
    uint32_t play[kMaxAiCostumes] = {};
    uint32_t load[kMaxAiCostumes] = {};
    int playCount = 0;
    int loadCount = 0;
    bool inLoadLayout = false;
    bool active = false;

    void reset()
    {
        std::memset(play, 0, sizeof play);
        std::memset(load, 0, sizeof load);
        playCount = loadCount = 0;
        inLoadLayout = active = false;
    }

    void setPlay(const uint32_t *ais, int count)
    {
        reset();
        const int n = std::clamp(count, 0, kMaxAiCostumes);
        for (int i = 0; i < n; ++i)
            play[i] = load[i] = ais[i];
        playCount = loadCount = n;
        active = true;
    }

    // wotm_split4::toLoadLayout: players 3..4 go at the front of the AI load path, AIs shift right by `extra`
    void enterLoadLayout(int extra, const uint32_t *extraCostumes)
    {
        if (!active)
            return;
        const int e = std::clamp(extra, 0, 2);
        const int keep = std::clamp(playCount, 0, kMaxAiCostumes - e);
        std::memset(load, 0, sizeof load);
        for (int k = 0; k < e; ++k)
            load[k] = extraCostumes[k];
        for (int j = 0; j < keep; ++j)
            load[e + j] = play[j];
        loadCount = e + keep;
        inLoadLayout = true;
    }

    void leaveLoadLayout()
    {
        if (!active)
            return;
        std::memset(load, 0, sizeof load);
        for (int i = 0; i < playCount; ++i)
            load[i] = play[i];
        loadCount = playCount;
        inLoadLayout = false;
    }

    uint32_t playAt(int ai) const { return ai >= 0 && ai < playCount ? play[ai] : 0u; }
    uint32_t loadAt(int ai) const
    {
        if (!inLoadLayout)
            return playAt(ai);
        return ai >= 0 && ai < loadCount ? load[ai] : 0u;
    }
};

// ---- Widened LevelPickups::s_highlightPickup[16..29] (0x7FEA320..0x7FEA358): retail s_highlightPickup (0x2AEC60) has 16 pointers
// immediately followed by s_activeList (0x2AECA0) and s_inUseList (0x2AECB0). Slots 16..29 live in kExtraHighlights instead.
struct ExtraHighlights
{
    static void clear(uint8_t *ram) { guestmem::fill(ram, kExtraHighlights, 0, 4u * kExtraSlotCount); }

    static uint32_t get(const uint8_t *ram, uint32_t slot)
    {
        return slot >= kRetailSlots && slot < kMaxSlots ? rd32(ram, kExtraHighlights + 4u * (slot - kRetailSlots)) : 0u;
    }

    static void set(uint8_t *ram, uint32_t slot, uint32_t node)
    {
        if (slot >= kRetailSlots && slot < kMaxSlots)
            guestmem::put<uint32_t>(ram, kExtraHighlights + 4u * (slot - kRetailSlots), node);
    }

    static void clearMatching(uint8_t *ram, uint32_t node)
    {
        if (!node)
            return;
        for (uint32_t i = 0; i < kExtraSlotCount; ++i)
        {
            const uint32_t a = kExtraHighlights + 4u * i;
            if (rd32(ram, a) == node)
                guestmem::put<uint32_t>(ram, a, 0u);
        }
    }
};

// Temporarily routes a single monster (slot 16..29) through retail s_highlightPickup[15] for checkpoint-free leaf/state hooks whose
// callees never read Monster::m_monsterNum or s_highlightPickup. Restores both retail slot 15 and m_monsterNum on scope exit.
struct HighlightBorrow
{
    uint8_t *ram = nullptr;
    uint32_t monster = 0;
    uint32_t origSlot = 0;
    uint32_t origRetail15 = 0;
    bool writeBack = false;
    bool active = false;

    HighlightBorrow(uint8_t *r, uint32_t m, bool wb) : ram(r), monster(m & 0x1FFFFFFFu), writeBack(wb)
    {
        if (!ram || !monster)
            return;
        const uint32_t s = rd32(ram, monster + 0x28u);
        if (s < kRetailSlots || s >= kMaxSlots)
            return;
        origSlot = s;
        origRetail15 = rd32(ram, kRetailHighlights + 15u * 4u);
        guestmem::put<uint32_t>(ram, kRetailHighlights + 15u * 4u, ExtraHighlights::get(ram, s));
        guestmem::put<uint32_t>(ram, monster + 0x28u, 15u);
        active = true;
    }

    ~HighlightBorrow()
    {
        if (!active)
            return;
        if (writeBack)
            ExtraHighlights::set(ram, origSlot, rd32(ram, kRetailHighlights + 15u * 4u));
        guestmem::put<uint32_t>(ram, kRetailHighlights + 15u * 4u, origRetail15);
        guestmem::put<uint32_t>(ram, monster + 0x28u, origSlot);
    }

    HighlightBorrow(const HighlightBorrow &) = delete;
    HighlightBorrow &operator=(const HighlightBorrow &) = delete;
};

// ---- fileStatus (0x445390) has 14 slots: the stage, 12 monster files and the end mark. Every reader and writer of it is one of the 27
// file.cpp accessors (src/common/file.cpp; nothing else in the game uses its addresses), so in a big fight they all run on this
// 32-file table instead, and slots 0 to 13 are mirrored into the retail struct (counts capped at 13) for the native layer's readers.
constexpr uint32_t kRetailFiles = 0x445390u;
constexpr uint32_t kSlots = 33;   // 32 files and the end mark
enum Kind : uint32_t { kTex = 0, kNgp = 1, kRes = 2 };
enum MaxKind : uint32_t { kMaxTexId = 0, kMaxTexAddr = 1, kMaxResAddr = 2 };
constexpr uint32_t kFiles = kBase + 0x10;                              // marker at kBase; then three arrays of 33 addresses and counts
constexpr uint32_t kArrayBytes = 4 * kSlots + 4;                       // the addresses, then the count (a word)
constexpr uint32_t kNames = kFiles + 3 * kArrayBytes;                  // 33 names of 9 bytes
constexpr uint32_t kMaxes = (kNames + 9 * kSlots + 1) & ~1u;           // three arrays of 33 halfwords
constexpr uint32_t kFilesEnd = kMaxes + 3 * 2 * kSlots;

struct FileTable
{
    // the retail struct's arrays (FileStatus in src/common/file.cpp: 14 entries each)
    static constexpr uint32_t kRetailAddr[3] = {0x000, 0x03C, 0x078}, kRetailCount[3] = {0x038, 0x074, 0x0B0};
    static constexpr uint32_t kRetailNames = 0x0B1, kRetailMax[3] = {0x130, 0x14C, 0x168};
    static constexpr uint32_t kExtra[3] = {0x70, 0x80, 0x70};   // what fileAdd*File adds past the 128-byte rounding

    static uint32_t arrayAt(Kind k) { return kFiles + kArrayBytes * k; }
    static uint32_t countAt(Kind k) { return arrayAt(k) + 4 * kSlots; }
    static uint32_t nameAddr(uint32_t i) { return kNames + 9 * i; }
    static uint32_t maxAt(MaxKind m, uint32_t i) { return kMaxes + 2 * kSlots * m + 2 * i; }

    static bool active(const uint8_t *ram) { return rd32(ram, kBase) == kMarker; }
    // the count as a host index: clamped to 0..32 whatever the RAM holds (a state from another PC, say)
    static int32_t count(const uint8_t *ram, Kind k) { return std::clamp<int32_t>(static_cast<int32_t>(rd32(ram, countAt(k))), 0, int32_t(kSlots) - 1); }
    static uint32_t addr(const uint8_t *ram, Kind k, int32_t i)
    {
        return i >= 0 && i < count(ram, k) ? rd32(ram, arrayAt(k) + 4 * uint32_t(i)) : 0u;
    }
    static uint32_t next(const uint8_t *ram, Kind k) { return rd32(ram, arrayAt(k) + 4 * uint32_t(count(ram, k))); }
    static uint32_t nextSlot(const uint8_t *ram, Kind k) { return arrayAt(k) + 4 * uint32_t(count(ram, k)); }
    // getNext*LoadAddr: the next file of kind k loads at next(k), except in a runtime of `ramSize` past the 64 MB layout, where one that
    // would start less than kSpillMargin under these tables goes above the layout, after the highest file of any kind already there
    static uint32_t loadAddr(const uint8_t *ram, Kind k, uint32_t ramSize)
    {
        const uint32_t n = next(ram, k);
        if (ramSize <= guestmem::kLayoutTop || n >= guestmem::kLayoutTop || n + kSpillMargin <= kBase)
            return n;
        uint32_t high = guestmem::kLayoutTop;
        for (const Kind j : {kTex, kNgp, kRes})
            if (const uint32_t e = next(ram, j); e > high)
                high = e;
        return high;
    }
    static uint16_t max(const uint8_t *ram, MaxKind m, uint32_t i) { return i < kSlots ? rd16(ram, maxAt(m, i)) : 0; }

    // slots 0 to 13 into the retail struct, counts capped at 13 (the drawing and the load log read it)
    static void mirror(uint8_t *ram)
    {
        for (uint32_t k = 0; k < 3; ++k)
        {
            guestmem::copy(ram, kRetailFiles + kRetailAddr[k], ram + arrayAt(Kind(k)), 4 * 14);
            guestmem::put<uint8_t>(ram, kRetailFiles + kRetailCount[k], uint8_t(std::min<int32_t>(count(ram, Kind(k)), 13)));
            guestmem::copy(ram, kRetailFiles + kRetailMax[k], ram + maxAt(MaxKind(k), 0), 2 * 14);
        }
        guestmem::copy(ram, kRetailFiles + kRetailNames, ram + kNames, 9 * 14);
    }

    // the table takes over from the retail struct as it stands (at a match's setup, before its level loads)
    static void activate(uint8_t *ram)
    {
        guestmem::fill(ram, kBase, 0, 0x1000u);   // the whole page: the file table and the side row
        for (uint32_t k = 0; k < 3; ++k)
        {
            guestmem::copy(ram, arrayAt(Kind(k)), ram + kRetailFiles + kRetailAddr[k], 4 * 14);
            guestmem::put<uint32_t>(ram, countAt(Kind(k)), static_cast<int8_t>(ram[kRetailFiles + kRetailCount[k]]));
            guestmem::copy(ram, maxAt(MaxKind(k), 0), ram + kRetailFiles + kRetailMax[k], 2 * 14);
        }
        guestmem::copy(ram, kNames, ram + kRetailFiles + kRetailNames, 9 * 14);
        guestmem::put<uint32_t>(ram, kBase, kMarker);
    }
    static void deactivate(uint8_t *ram) { guestmem::put<uint32_t>(ram, kBase, 0u); }

    // where a file of `size` bytes at `a` ends, as fileAdd*File rounds it: up to 128, plus the kind's extra
    static uint64_t endOf64(Kind k, uint32_t a, uint32_t size)
    {
        uint64_t end = uint64_t(a) + size;
        if (end & 0x7Fu)
            end += 0x80u - (end & 0x7Fu) + kExtra[k];
        return end;
    }
    static uint32_t endOf(Kind k, uint32_t a, uint32_t size) { return static_cast<uint32_t>(endOf64(k, a, size)); }
    // fileAdd*File: the slot gets addr and the next one its end; false (nothing written) past 32 files, when the file's rounded end
    // reaches these tables, or when a spilled file above the 64 MB layout reaches spillCap(ramSize)
    static bool add(uint8_t *ram, Kind k, uint32_t a, uint32_t size, uint32_t ramSize = guestmem::kLayoutTop)
    {
        const int32_t i = count(ram, k);
        const uint64_t end64 = endOf64(k, a, size);
        const uint32_t cap = spillCap(ramSize);
        if (i + 1 >= int32_t(kSlots) || (end64 > kBase && a < kTablesEnd) || (a >= guestmem::kLayoutTop && end64 > cap))
            return false;
        const uint32_t end = static_cast<uint32_t>(end64);
        guestmem::put<uint32_t>(ram, arrayAt(k) + 4 * uint32_t(i), a);
        guestmem::put<uint32_t>(ram, arrayAt(k) + 4 * uint32_t(i + 1), end);
        guestmem::put<uint32_t>(ram, countAt(k), uint32_t(i + 1));
        if (k == kRes)   // fileAddResFile clears the slot's maxima first
            for (uint32_t m = 0; m < 3; ++m)
                guestmem::put<uint16_t>(ram, maxAt(MaxKind(m), uint32_t(i)), 0);
        mirror(ram);
        return true;
    }
    // fileOnly*File: the table holds just this file
    static void only(uint8_t *ram, Kind k, uint32_t a, uint32_t size)
    {
        guestmem::put<uint32_t>(ram, countAt(k), 0u);
        const uint32_t end = endOf(k, a, size);
        guestmem::put<uint32_t>(ram, arrayAt(k), a);
        guestmem::put<uint32_t>(ram, arrayAt(k) + 4, end);
        guestmem::put<uint32_t>(ram, countAt(k), 1u);
        mirror(ram);
    }
    // fileAddName: the last NGP's name, up to 8 letters
    static void addName(uint8_t *ram, uint32_t src)
    {
        const int32_t n = count(ram, kNgp);
        if (n < 1)
            return;
        char name[9] = {};
        for (uint32_t j = 0; j < 8 && ram[(src + j) & kRamMask]; ++j)
            name[j] = static_cast<char>(ram[(src + j) & kRamMask]);
        guestmem::copy(ram, nameAddr(uint32_t(n - 1)), name, 9);
        mirror(ram);
    }
    static void setMax(uint8_t *ram, MaxKind m, uint32_t i, uint16_t v)
    {
        if (i >= kSlots)
            return;
        guestmem::put<uint16_t>(ram, maxAt(m, i), v);
        mirror(ram);
    }
    // fileInitBeforeDbLoad
    static void clearMax(uint8_t *ram)
    {
        guestmem::fill(ram, kMaxes, 0, 3 * 2 * kSlots);
        mirror(ram);
    }
    // getIdxOfAddr / getIdxOfResAddr
    static int32_t idxOfAddr(const uint8_t *ram, Kind k, uint32_t a)
    {
        for (int32_t i = 0; i < count(ram, k); ++i)
            if (rd32(ram, arrayAt(k) + 4 * uint32_t(i)) == a)
                return i;
        return -1;
    }
    // getIdxOfName, with fileStringCompare: equal up to the terminator, within 16 bytes
    static int32_t idxOfName(const uint8_t *ram, uint32_t name)
    {
        for (int32_t i = 0; i < count(ram, kNgp); ++i)
            for (uint32_t j = 0; j < 16; ++j)
            {
                const uint8_t a = ram[(name + j) & kRamMask], b = ram[nameAddr(uint32_t(i)) + j];
                if (a != b)
                    break;
                if (!a)
                    return i;
            }
        return -1;
    }
};

// The loaded NGP (never the stage, file 0) holding guest address `a`, such as a monster's model: from the 32-file table in a big
// fight, else from the retail fileStatus (13 NGPs). Its index (-1 when no file holds it), and its start in `lo`.
inline int32_t ngpIndexHolding(const uint8_t *ram, uint32_t a, uint32_t &lo)
{
    a &= 0x1FFFFFFFu;
    const bool big = FileTable::active(ram);
    const int32_t n = big ? FileTable::count(ram, kNgp) : std::min<int32_t>(ram[kRetailFiles + FileTable::kRetailCount[kNgp]], 13);
    const uint32_t array = big ? FileTable::arrayAt(kNgp) : kRetailFiles + FileTable::kRetailAddr[kNgp];
    for (int32_t i = 1; i < n; ++i)
    {
        lo = rd32(ram, array + 4u * uint32_t(i)) & 0x1FFFFFFFu;
        const uint32_t hi = rd32(ram, array + 4u * uint32_t(i + 1)) & 0x1FFFFFFFu;
        if (a >= lo && a < hi)
            return i;
    }
    lo = 0;
    return -1;
}
// That file's name ("LIZARD4"); empty when no file holds `a`
inline std::string ngpHolding(const uint8_t *ram, uint32_t a)
{
    uint32_t lo;
    const int32_t i = ngpIndexHolding(ram, a, lo);
    if (i < 0)
        return {};
    const uint32_t at = FileTable::active(ram) ? FileTable::nameAddr(uint32_t(i)) : kRetailFiles + FileTable::kRetailNames + 9u * uint32_t(i);
    const char *s = reinterpret_cast<const char *>(ram + at);
    return std::string(s, strnlen(s, 9));
}
// That file's start (the .NGP image's base in guest RAM); 0 when no file holds `a`
inline uint32_t ngpStartHolding(const uint8_t *ram, uint32_t a)
{
    uint32_t lo;
    return ngpIndexHolding(ram, a, lo) >= 0 ? lo : 0u;
}

// A CD read of `sectors` 2048-byte sectors into buf would run past the runtime's RAM (`ramSize`), where the runtime's mask would wrap it
// to the bottom of RAM: the address is taken without the KSEG bits only, never folded into the RAM
inline bool readPastRam(uint32_t buf, uint32_t sectors, uint32_t ramSize)
{
    return uint64_t(buf & 0x1FFFFFFFu) + uint64_t(sectors) * 2048u > ramSize;
}

// A CD read of `sectors` 2048-byte sectors into buf would cross spillCap(ramSize): kSpillLimit in a >64 MB runtime (below the
// super map tables, the extra slot table and its downward-step window), or ramSize in a 64 MB runtime.
inline bool readPastSpillCap(uint32_t buf, uint32_t sectors, uint32_t ramSize)
{
    return readPastRam(buf, sectors, spillCap(ramSize));
}

// A CD read of `sectors` 2048-byte sectors into buf stays inside the global memory stack's big-map pool (wotm_bigmap.hpp memStackPool):
// a buffer the game took from its memory stack, past the spill cap but its own (KSEG bits aside)
inline bool readInMemPool(uint32_t buf, uint32_t sectors)
{
    const uint64_t a = buf & 0x1FFFFFFFu, end = a + uint64_t(sectors) * 2048u;
    return a >= bigmap::kMemPool && end <= uint64_t(bigmap::kMemPool) + bigmap::kMemPoolBytes;
}

// A CD read of `sectors` 2048-byte sectors into buf would write over these tables' page (sceCdRead: every disc file the game loads
// goes through it, so this is seen before the bytes land)
inline bool readReachesTables(uint32_t buf, uint32_t sectors)
{
    const uint64_t a = buf & kRamMask, end = a + uint64_t(sectors) * 2048u;
    return end > kBase && a < kTablesEnd;
}

// ---- animMgrs[14] (0x735690, one animation manager per loaded NGP file) is followed by animEvalTable[6][3] (0x7356C8, the curve
// evaluators animCurveEvaluate jumps through): the 15th file's manager lands on animEvalTable[0][0]. In a big fight animCurveEvaluate
// takes its evaluator from a copy taken before that happens, and the table's 18 words serve as animMgrs[14..31]. Only animCurveEvaluate
// and the static initializer use the table.
constexpr uint32_t kAnimMgrs = 0x735690u, kEvalTable = 0x7356C8u, kEvalWords = 18;

struct EvalCopy
{
    uint32_t words[kEvalWords] = {};
    bool valid = false;

    static bool code(uint32_t v) { return v == 0 || (v >= 0x100000u && v < 0x400000u); }
    // true when every word still looks like code (no manager has landed on the table yet)
    bool capture(const uint8_t *ram)
    {
        uint32_t live[kEvalWords];
        for (uint32_t i = 0; i < kEvalWords; ++i)
            if (!code(live[i] = rd32(ram, kEvalTable + 4 * i)))
                return false;
        if (std::all_of(live, live + kEvalWords, [](uint32_t w) { return w == 0; }))   // not initialized yet, or already cleared
            return false;
        std::memcpy(words, live, sizeof live);
        return valid = true;
    }
    uint32_t evaluator(uint32_t curveType, uint32_t dataType) const
    {
        return valid && curveType < 6 && dataType < 3 ? words[3 * curveType + dataType] : 0u;
    }
};

// ---- EnemyInfo::s_info (0x7CD570) is [15][15]: rows of 0x2D0 bytes, 0x2A30 bytes in all. The 16th slot's row would land on
// 0x7CFFA0..0x7D0270 (__ti9FinalBoss, PedGroup::s_allPedGroups and the start of PathNet::ped). Nine functions compute the table's
// base themselves, so it can't move: the 16th row lives in a side buffer in guest RAM (in every rollback snapshot) and is swapped into
// place only while one of them runs, the data it covers going back on return.
constexpr uint32_t kEnemyInfo = 0x7CD570u, kRowLen = 0x2D0u, kRow16 = kEnemyInfo + 15u * kRowLen;
constexpr uint32_t kRowSide = (kFilesEnd + 0xFu) & ~0xFu;
static_assert(kRowSide + kRowLen <= kTablesEnd, "the big-fight tables fit in one page");

struct RowSwap
{
    int depth = 0;
    uint8_t covered[kRowLen] = {};

    void enter(uint8_t *ram)
    {
        if (depth++ == 0)
        {
            std::memcpy(covered, ram + kRow16, kRowLen);
            guestmem::copy(ram, kRow16, ram + kRowSide, kRowLen);
        }
    }
    void leave(uint8_t *ram)
    {
        if (depth > 0 && --depth == 0)
        {
            guestmem::copy(ram, kRowSide, ram + kRow16, kRowLen);
            guestmem::copy(ram, kRow16, covered, kRowLen);
        }
    }
    // EnemyInfo::getInfo hands its callers a pointer into the row, which they read after the swap is undone: one into the 16th row
    // points at the side buffer instead (leave() has just copied the row there, and the next enter() copies it back)
    static uint32_t rebase(uint32_t p) { return p >= kRow16 && p < kRow16 + kRowLen ? kRowSide + (p - kRow16) : p; }
    // the row in place for one user's call, out again when the scope ends (also when the call is left by an exception)
    struct Scope
    {
        RowSwap &swap;
        uint8_t *ram;
        Scope(RowSwap &s, uint8_t *r) : swap(s), ram(r) { swap.enter(ram); }
        ~Scope() { swap.leave(ram); }
    };
};

// ---- AI costumes: AI i reads m_costume[2 + i] (Shell +0x2BE0, 12 entries). Entry 12 is m_mode, which the four loaders read, so it is
// never written: the AIs on it take m_mode's value as their costume (takesModeCostume). Entries 13 to 16 are Shell +0x2C14 to +0x2C20
// (three unnamed words and m_mono), which none of LoadMonstersDB, LoadTexture, LoadResTexture and InitPlayers reads: from the match
// setup until InitPlayers returns they hold the costumes, then they get their own values back.
constexpr uint32_t kLentCostumes = 0x2C14u;   // offset in the Shell (the runtime passes wotm::sym::shellInfo as `shell`)

struct CostumeLend
{
    uint32_t saved[4] = {};    // the words' own values, while lent
    uint32_t values[4] = {};   // the fight's m_costume[13..16] (keep), lent again around every later InitPlayers
    bool lent = false, kept = false;

    // after the match setup wrote the costumes: they are the fight's (a retry or rematch calls InitPlayers in place, and it reads them)
    void keep(const uint8_t *ram, uint32_t shell = 0)
    {
        for (uint32_t i = 0; i < 4; ++i)
            values[i] = rd32(ram, shell + kLentCostumes + 4 * i);
        kept = true;
    }
    // around an InitPlayers after the first: the words hold the fight's costumes again until giveBack
    void lendAgain(uint8_t *ram, uint32_t shell = 0)
    {
        if (lent || !kept)
            return;
        lend(ram, shell);
        for (uint32_t i = 0; i < 4; ++i)
            guestmem::put<uint32_t>(ram, shell + kLentCostumes + 4 * i, values[i]);
    }

    void lend(const uint8_t *ram, uint32_t shell = 0)
    {
        if (lent)
            return;
        for (uint32_t i = 0; i < 4; ++i)
            saved[i] = rd32(ram, shell + kLentCostumes + 4 * i);
        lent = true;
    }
    void giveBack(uint8_t *ram, uint32_t shell = 0)
    {
        if (!lent)
            return;
        for (uint32_t i = 0; i < 4; ++i)
            guestmem::put<uint32_t>(ram, shell + kLentCostumes + 4 * i, saved[i]);
        lent = false;
    }
};

// The AIs (0-based) whose costume entry is m_costume[12] (m_mode) at some point: in play layout AI 10; with 3 or 4 players also the
// AI that wotm_split4's load layout puts there (players 3 and 4 first on the AI path). Their costume is m_mode's value.
inline std::vector<int> takesModeCostume(int players, int ais)
{
    std::vector<int> out;
    const int extra = players >= 3 ? std::min(players, 4) - 2 : 0;
    if (extra > 0 && 10 - extra < ais)
        out.push_back(10 - extra);
    if (ais > 10)
        out.push_back(10);
    return out;
}

// The first AI (0-based) of takesModeCostume whose monster has no costume `mode` on the disc (a boss: assboss has costumes 0 and 1,
// jelly and final only 0), -1 when there is none. A missing costume reads as 0 bytes and the stage load never ends, so such a fight
// is refused. `monsters`: the game's monster indices, players first, then the AIs.
inline int modeCostumeProblem(int players, const std::vector<int> &monsters, int mode)
{
    const int ais = static_cast<int>(monsters.size()) - players;
    for (const int ai : takesModeCostume(players, ais))
        if (wotm_monsters::costumes(monsters[size_t(players + ai)]) <= mode)
            return ai;
    return -1;
}

// A fight's big-fight state: its tables turned on at its setup when it has more than 8 monsters, off again (the evaluators given back
// to the game) when a later fight has 8 or fewer
struct Fight
{
    bool on = false;
    EvalCopy eval;
    RowSwap rows;
    CostumeLend costumes;

    // the evaluators as the static initializer left them (at the first animationSetGlobal, before any 15th manager)
    void capture(const uint8_t *ram)
    {
        if (!eval.valid)
            eval.capture(ram);
    }
    void set(uint8_t *ram, int monsters)
    {
        const bool big = bigfight::big(monsters);
        if (big && !on)
        {
            capture(ram);   // before any 15th manager lands on the evaluators
            FileTable::activate(ram);
            rows = RowSwap{};
        }
        else if (!big && on)
        {
            FileTable::deactivate(ram);
            if (eval.valid)   // animMgrs[14..31] lived on the evaluators: the game's own animCurveEvaluate reads them again
                guestmem::copy(ram, kEvalTable, eval.words, sizeof eval.words);
        }
        on = big;
    }
    // after animationInitGlobal (which clears animMgrs[0..13]): in a big fight, managers 14 to 31 too
    void afterAnimationInit(uint8_t *ram)
    {
        if (!on)
            return;
        capture(ram);   // the first load of a process: the evaluators are still there
        guestmem::fill(ram, kEvalTable, 0, 4 * kEvalWords);
    }
};
}
