// ABOUTME: Super maps (super map Phase 1): the stage tables a large world outgrows, moved into the server copy's RAM above the 64 MB
// ABOUTME: layout while the big-map gate (g_wotmBigMap) is on; pure functions over guest RAM (the hooks are in runtime/wotm_bigmap.inc).
#pragma once

#include "wotm_guestmem.hpp"
#include "wotm_levelpatch.hpp"   // a stage's big map setting (StageInfo, wanted)

#include <cstdint>
#include <cstring>

namespace wotm::bigmap
{
// ---- Where the game keeps the tables (the retail BSS) and who reaches them (tools/bigmap_sites.py over the translated game). Each
// table is addressed through a lui of its base's upper half (config/bigmap_sites.csv lists the instructions that finish the address);
// while g_wotmBigMap is set those sites form the moved address instead (the recompiler's [[remap]], gate g_wotmBigMap). Neighbours
// from wotm_syms.h, sizes from the symbol table.
//   Interactives::s_dbInteractive  0x7D3620  0x1000 (1024 words)   init, addInteractive, setInteractive, getInteractive, dispatchHit
//   PedGroup::s_allPedGroups       0x7CFFB0  0x50   (20 words)     the PedGroup ctor, TurnOffAllPeds, start/endCinema, squish/fleeGlobal
//   texInfo                        0x50F100  0x3E80 (1000 x 16)    texm*.cpp (13 functions) and hierTraverseAsm
//   AiPathNet::monster             0x7C3CB0  0x5B80                Monster::init, updateClosestPath, AiNavigator::PathInfo::init, the
//                                                                  static init of AiPathTool::instance (0x25C4F0)
//   PathNet::fodder                0x7CA4D0  0x3010 (256 nodes)    the vehicle pickups' ctors, TheGame::genericEventHandler, the static
//                                                                  init of PathTool::instance (0x2AAC00)
//   PathNet::ped                   0x7D0000  0x3010 (256 nodes)    the PedGroup ctor, the static init of the pedestrians' PathTool
//                                                                  (0x705BF0)
// s_numInteractives (0x6F8DF8) and s_numPedGroups (0x6F7B00) stay where they are: only the arrays move.
constexpr uint32_t kStockInteractives = 0x7D3620u, kStockInteractiveSlots = 1024u;
constexpr uint32_t kStockPedGroups = 0x7CFFB0u, kStockPedGroupSlots = 20u;
constexpr uint32_t kStockTexInfo = 0x50F100u, kStockTexIds = 1000u, kTexInfoStride = 16u;
constexpr uint32_t kStockMonsterNet = 0x7C3CB0u, kMonsterNetBytes = 0x5B80u;
constexpr uint32_t kStockFodderNet = 0x7CA4D0u, kStockPedNet = 0x7D0000u, kStockPathNetBytes = 0x3010u;
// The words that hold a net's address formed before a fight, so the gate repoints them: the PathTools' (PathTool::m_net at +0x4050,
// set by the boot's static init through the ctor 0x17F390 / 0x107A00) and two initialized globals that hold &AiPathNet::monster
// in the ELF's data (Ai::s_pathNet, read by Ai::updatePathNet; AiNavigator::s_net, read by seek, arrive, tag, pathSeek and
// getFleePath through $gp). tools/bigmap_sites.py --data lists the data words that hold a table's address.
constexpr uint32_t kAiPathTool = 0x25C4F0u, kFodderPathTool = 0x2AAC00u, kPedPathTool = 0x705BF0u, kToolNetOff = 0x4050u;
constexpr uint32_t kAiPathNetGlobal = 0x6F7918u, kNavigatorNetGlobal = 0x6F7A14u;

// ---- The moved tables, in the 128 MB above the 64 MB layout, under the past-16 table's window (wotm_bigfight.hpp kExtraWindowLo)
// and above every spilled file (wotm_bigfight.hpp kSpillLimit is kBase). Page 0 holds the marker the drawing reads. The tool reads
// the addresses from this file (tools/bigmap_sites.py): keep them literal.
constexpr uint32_t kBase = 0x7E00000u;
constexpr uint32_t kMarker = 0x4D474942u;   // "BIGM": the moved tables are the ones in use
// DbInteractive *[2048]: an interactive's id is its slot, and the game keeps it in 11 bits (_hierhead::id2, the hat tests' result,
// include/hd.h HD_RESULT_SET_IDS), so slot 2048 would be id 0 again. The page up to kPedGroups is spare.
constexpr uint32_t kInteractives = 0x7E01000u;
constexpr uint32_t kInteractiveSlots = 2048u;
constexpr uint32_t kPedGroups = 0x7E05000u;         // PedGroup *[64]
constexpr uint32_t kPedGroupSlots = 64u;
constexpr uint32_t kTexInfo = 0x7E06000u;           // TexInfo[4096]
constexpr uint32_t kTexIds = 4096u;
constexpr uint32_t kMonsterNet = 0x7E16000u;        // AiPathNet: 300 nodes at +0x10 (the class fixes them), paths from +0x3850
constexpr uint32_t kMonsterNetBig = 0xE000u;
constexpr uint32_t kFodderNet = 0x7E24000u;         // PathNet: 16-byte header, then 0x30-byte nodes
constexpr uint32_t kPedNet = 0x7E55000u;
constexpr uint32_t kPathNetBig = 0x31000u;
constexpr uint32_t kEnd = kPedNet + kPathNetBig;    // 0x7E86000
// A super map's stage image: linked for 0xA00000 like every stage, where LoadLevelDB inflates it, LoadLevelDB hands it to
// fileOnlyNgpFile and LoadLevelFiles to dbInitDb (each a bare lui 0xA0, the sites of tools/bigmap_sites.py's "stage"). Under
// g_wotmBigStage those three form kStage instead: the image, and the monsters' files after it, load above the 64 MB layout.
constexpr uint32_t kStockStage = 0xA00000u;
constexpr uint32_t kStage = 0x4000000u;

static_assert(kInteractives == kBase + 0x1000u && kPedGroups >= kInteractives + 4u * kInteractiveSlots && kPedGroups % 0x1000u == 0u, "in order");
static_assert(kTexInfo >= kPedGroups + 4u * kPedGroupSlots && kTexInfo % 0x1000u == 0u, "page aligned");
static_assert(kMonsterNet == kTexInfo + kTexIds * kTexInfoStride && kFodderNet == kMonsterNet + kMonsterNetBig, "packed");
static_assert(kPedNet == kFodderNet + kPathNetBig, "packed");
static_assert(kMonsterNetBig >= kMonsterNetBytes && kPathNetBig >= kStockPathNetBytes, "each moved table holds the retail one");
static_assert(kBase > guestmem::kLayoutTop, "above the layout");   // wotm_bigfight.hpp asserts kEnd under the past-16 table's window
// The level patch's big arena ends where these tables start, and its Interactives budget is the moved table's slots
// (wotm_levelpatch.hpp kBigArena, kBigInteractives: that header cannot include this one)
static_assert(levelpatch::kBigArenaEnd == kBase, "the big arena ends at the moved tables");
static_assert(levelpatch::kBigInteractives == kInteractiveSlots, "the big arena's Interactives budget is the moved table's");

inline uint32_t rd32(const uint8_t *ram, uint32_t a) { uint32_t v; std::memcpy(&v, ram + a, 4); return v; }

// A runtime with RAM for the tables: only the server's copy (128 MB). The 64 MB game (desktop, browser) never turns the gate on.
inline constexpr bool hasRam(uint32_t ramSize) { return ramSize > guestmem::kLayoutTop && kEnd <= ramSize; }

// Whether the moved tables are in use, from guest RAM (the drawing and anything else outside the game thread). `ramSize` is the
// bytes `ram` holds: a 64 MB runtime has no marker to read.
inline bool inUse(const uint8_t *ram, uint32_t ramSize) { return hasRam(ramSize) && rd32(ram, kBase) == kMarker; }

inline uint32_t texInfoBase(const uint8_t *ram, uint32_t ramSize) { return inUse(ram, ramSize) ? kTexInfo : kStockTexInfo; }
inline uint32_t texIdCount(bool on) { return on ? kTexIds : kStockTexIds; }
inline uint32_t interactiveSlots(bool on) { return on ? kInteractiveSlots : kStockInteractiveSlots; }

// One table the gate moves: where the game keeps it, where it goes, and the bytes both hold (the retail size)
struct Table
{
    uint32_t stock, moved, stockBytes, movedBytes;
};
constexpr Table kTables[] = {
    {kStockInteractives, kInteractives, 4u * kStockInteractiveSlots, 4u * kInteractiveSlots},
    {kStockPedGroups, kPedGroups, 4u * kStockPedGroupSlots, 4u * kPedGroupSlots},
    {kStockTexInfo, kTexInfo, kTexInfoStride * kStockTexIds, kTexInfoStride * kTexIds},
    {kStockMonsterNet, kMonsterNet, kMonsterNetBytes, kMonsterNetBig},
    {kStockFodderNet, kFodderNet, kStockPathNetBytes, kPathNetBig},
    {kStockPedNet, kPedNet, kStockPathNetBytes, kPathNetBig},
};
struct Pointer
{
    uint32_t at, stock, moved;
};
constexpr Pointer kPointers[] = {
    {kAiPathTool + kToolNetOff, kStockMonsterNet, kMonsterNet},
    {kFodderPathTool + kToolNetOff, kStockFodderNet, kFodderNet},
    {kPedPathTool + kToolNetOff, kStockPedNet, kPedNet},
    {kAiPathNetGlobal, kStockMonsterNet, kMonsterNet},
    {kNavigatorNetGlobal, kStockMonsterNet, kMonsterNet},
};

// Turns the moved tables on (the game thread, at the entry of Shell::LoadLevelFiles, before any of them is written for the stage):
// what the game holds in each retail table goes into its moved one, the rest of which is cleared, the net pointers (kPointers) point
// at the moved nets and the marker goes in. The retail tables keep their bytes, untouched while the gate is on.
inline void turnOn(uint8_t *ram)
{
    for (const Table &t : kTables)
    {
        guestmem::move(ram, t.moved, t.stock, t.stockBytes);
        guestmem::fill(ram, t.moved + t.stockBytes, 0, t.movedBytes - t.stockBytes);
    }
    for (const Pointer &p : kPointers)
        guestmem::put<uint32_t>(ram, p.at, p.moved);
    guestmem::put<uint32_t>(ram, kBase, kMarker);
}

// Turns them off again (the same place, for a stage without the gate): the first retail-size bytes of each moved table go back
// (what is past them belonged to the big map's stage, which the next load replaces), the net pointers point at the retail nets and
// the marker goes.
inline void turnOff(uint8_t *ram)
{
    for (const Table &t : kTables)
        guestmem::move(ram, t.stock, t.moved, t.stockBytes);
    for (const Pointer &p : kPointers)
        guestmem::put<uint32_t>(ram, p.at, p.stock);
    guestmem::put<uint32_t>(ram, kBase, 0u);
}

// Where a level patch (wotm_levelpatch.inc applyFor, at the stage's dbInitDb, after the gate latched) cuts the traffic and
// pedestrian nets and fills texInfo for its props: the tables the game reads, the moved ones while the gate is on
struct PatchTargets
{
    uint32_t fodderNet, pedNet, texInfo;
};
inline PatchTargets patchTargets(bool on)
{
    return on ? PatchTargets{kFodderNet, kPedNet, kTexInfo} : PatchTargets{kStockFodderNet, kStockPedNet, kStockTexInfo};
}

// The RAM the moved tables take while the gate is on (the marker page through the last table), for the rollback snapshot and the
// state a joiner gets (wotm_rollback.inc upperRamRanges). False with the gate off: nothing there is in use.
inline bool rollbackRange(bool on, uint32_t &lo, uint32_t &hi)
{
    lo = kBase;
    hi = (kEnd + 0xFFFu) & ~0xFFFu;
    return on;
}

// The big-map gate (g_wotmBigMap). Only a runtime with RAM for the tables can arm it; it is armed for the stages that ask for it
// (their level patch's "bigMap", or WOTM_BIGMAP=1: wanted) and takes effect at the next stage load, so a fight never changes tables
// midway.
struct Gate
{
    uint32_t ramSize = guestmem::kLayoutTop;
    bool armed = false;
    bool active = false;

    // The next stage wants the moved tables. Returns false (and stays unarmed) when this runtime has no room for them.
    bool arm(bool wanted)
    {
        armed = wanted && hasRam(ramSize);
        return armed || !wanted;
    }

    enum Change { kNone, kOn, kOff };
    // Game thread, entry of Shell::LoadLevelFiles: the gate takes the armed state; the change tells the caller to turnOn/turnOff
    Change onStageLoad()
    {
        if (armed == active)
            return kNone;
        active = armed;
        return active ? kOn : kOff;
    }
};

// Whether a stage asks for the moved tables at the match setup: its level patch's "bigMap" (wotm::levelpatch::infoFor; nullptr when
// the stage has no patch with it), or WOTM_BIGMAP=1 (`envWanted`) for a test run.
inline bool wanted(const levelpatch::StageInfo *info, bool envWanted) { return envWanted || (info && info->bigMap); }
}
