// ABOUTME: Super maps (super map Phase 1): the stage tables a large world outgrows, moved into the server copy's RAM above the 64 MB
// ABOUTME: layout while the big-map gate (g_wotmBigMap) is on; pure functions over guest RAM (the hooks are in runtime/wotm_bigmap.inc).
#pragma once

#include "wotm_guestmem.hpp"
#include "wotm_levelpatch.hpp"   // a stage's big map settings (StageInfo, choose)
#include "wotm_stagemap.hpp"   // the stage tree's child slots (relocateTree)

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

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

// The global memory stack's pool (MemoryStack::global, which `g_mem` points at; include/memory_stack.h). The retail one is 512 KB of
// the ELF's data (MemoryStack::globalPool), and nothing checks its end: a fight's setup takes from it for every monster's AI and every
// traffic car, and a 16-monster fight with 80 traffic cars (a dense big map) runs it 0xD0 bytes past its end, over the data that
// follows. Behind the gate the stack takes 1 MB above the 64 MB layout instead, right under the level patch's big arena (0x6E00000;
// the spilled files stop under it, wotm_bigfight.hpp kSpillLimit). The pool is chosen when the stack is cleared (MemoryStack::clear,
// before each fight's database load), so nothing in it outlives the change.
struct Pool { uint32_t start, end; };
constexpr uint32_t kStockMemPool = 0x800E90u, kStockMemPoolBytes = 0x80000u;
constexpr uint32_t kMemPool = 0x6D00000u, kMemPoolBytes = 0x100000u;
constexpr Pool memStackPool(bool on)
{
    return on ? Pool{kMemPool, kMemPool + kMemPoolBytes} : Pool{kStockMemPool, kStockMemPool + kStockMemPoolBytes};
}

// The big-map gate (g_wotmBigMap). Only a runtime with RAM for the tables can arm it; it is armed for the stages that ask for it
// (their level patch's "bigMap", or WOTM_BIGMAP=1: choose) and takes effect at the next stage load, so a fight never changes tables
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

// The pool of the fight whose setup armed (or left unarmed) the gate. Its clear runs before its stage load, while the gate may still be
// on from the fight before, so the choice is `armed`'s, never `active`'s
constexpr Pool memStackPool(const Gate &g) { return memStackPool(g.armed); }

// Moves a stage image loaded at `img` instead of the address it is linked for (kStockStage): what dbsRelocateViaPtrListFile does
// for a monster's image, which the game never does for the stage. The image's header roots (words 1..N, N = word 0) and the words
// its .PTR's first list names (byte offsets into the image) move by img - kStockStage; the .PTR's other two lists (texIds, GS words)
// are dbsRelocateFileZero's. `list` is the .PTR as dbsRelocateFileZero read it (at the next texture load address, untouched until
// dbInitDb). Returns the words moved: 0 when the image is at its linked address or when the header or the list names a word past
// the image's `size` bytes (nothing is written then).
inline uint32_t relocateStage(uint8_t *ram, uint32_t img, uint32_t size, uint32_t list, uint32_t ramSize)
{
    if (img == kStockStage || uint64_t(img) + size > ramSize || size < 4)
        return 0;
    const uint32_t roots = rd32(ram, img);
    if (uint64_t(roots) * 4 + 4 > size || uint64_t(list) + 4 > ramSize)
        return 0;
    const uint32_t n = rd32(ram, list);
    if (uint64_t(list) + 4 + uint64_t(n) * 4 > ramSize)
        return 0;
    for (uint32_t k = 0; k < n; ++k)
    {
        const uint32_t off = rd32(ram, list + 4 + 4 * k);
        if (uint64_t(off) + 4 > size)
            return 0;
    }
    const uint32_t delta = img - kStockStage;
    for (uint32_t k = 1; k <= roots; ++k)
        guestmem::put<uint32_t>(ram, img + 4 * k, rd32(ram, img + 4 * k) + delta);
    for (uint32_t k = 0; k < n; ++k)
    {
        const uint32_t at = img + rd32(ram, list + 4 + 4 * k);
        guestmem::put<uint32_t>(ram, at, rd32(ram, at) + delta);
    }
    return roots + n;
}

// The child slots the .PTR's pointer list leaves out. On the disc's stages that is every INTERACTIVE_STATE's child (+0xC), which
// dbsTraverse follows at dbInitDb (tools/stage_ptr_check.py --tree). After relocateStage, walks the moved image's tree from its
// header roots through every node's child slots (wotm::stagemap::slots, the map creator's table of them) and moves each slot still
// holding an address in the image's linked range. Returns the slots moved.
inline uint32_t relocateTree(uint8_t *ram, uint32_t img, uint32_t size, uint32_t ramSize)
{
    if (img == kStockStage || uint64_t(img) + size > ramSize || size < 4)
        return 0;
    const uint32_t delta = img - kStockStage;
    const stagemap::Mem m{{stagemap::Region{img, ram + img, size}}};
    auto moved = [&](uint32_t v) { return v >= img && v - img < size; };
    std::vector<bool> seen(size / 4 + 1, false);
    std::vector<uint32_t> todo;
    const uint32_t roots = rd32(ram, img);
    for (uint32_t k = 1; k <= roots && uint64_t(k) * 4 + 4 <= size; ++k)
        todo.push_back(rd32(ram, img + 4 * k));
    uint32_t count = 0;
    while (!todo.empty())
    {
        const uint32_t n = todo.back();
        todo.pop_back();
        if (!moved(n) || seen[(n - img) / 4])
            continue;
        seen[(n - img) / 4] = true;
        for (const uint32_t s : stagemap::slots(m, n))
        {
            uint32_t v = rd32(ram, s);
            if (v >= kStockStage && v - kStockStage < size)
            {
                v += delta;
                guestmem::put<uint32_t>(ram, s, v);
                ++count;
            }
            todo.push_back(v);
        }
    }
    return count;
}

// texmResRelocate places each .RTX's resident textures in the PS2's 4 MB of VRAM and calls exit(0) ("TRYING TO LOAD TOO MUCH TEXTURE
// INTO SPACKLE TEXTURE LOCATION") when they would pass the spackle texture's place. The call returns to 0x206B28, the loop's next
// step, so with a super map's tables the exit from there returns instead: the native drawing takes textures from texInfo's upload
// packets and the .RTX on the disc, not from a GS's 4 MB. Resident blocks past 4 MB still wrap in the packets' 14-bit TBP, so two
// textures there can share a VRAM key.
constexpr uint32_t kResAbortReturn = 0x206B28u;
inline bool skipsExit(uint32_t ra, bool on) { return on && ra == kResAbortReturn; }

// Draw distance and fog for a super map's stage (Phase 1 item 4). The game takes both from fogSetFogParms (the stage's reset file:
// near and far fog range, the fog's top value, the far clip that fogGetFarClipRange gives the view's far plane and hierCacheForAsm)
// and, on a stage with a time of day, from fogSetTODFogParms every frame. While the gate is on, the values set here replace the
// ones those calls pass; Phase 2's stage file fills them, until then WOTM_BIGMAP_FARCLIP=<units> and
// WOTM_BIGMAP_FOG=<near>,<far>[,<top>]. 0 keeps the stage's own value.
struct View
{
    float farClip = 0.f;                          // world units
    float fogMin = 0.f, fogMax = 0.f;             // the fog's near and far range (both set, near under far, or neither)
    float fogMaxVal = 0.f;                        // the fog's top value (255: none at the far range)

    static bool number(const char *&s, float &out)
    {
        char *end = nullptr;
        const float v = std::strtof(s, &end);
        if (end == s || !(v > 0.f) || !std::isfinite(v))
            return false;
        out = v;
        s = end;
        return true;
    }

    static View parse(const char *farClip, const char *fog)
    {
        View v;
        const char *s = farClip;
        float f = 0.f;
        if (s && number(s, f) && !*s)
            v.farClip = f;
        float lo = 0.f, hi = 0.f, top = 0.f;
        s = fog;
        if (s && number(s, lo) && *s == ',' && number(++s, hi) && lo < hi)
        {
            if (!*s)
                v.fogMin = lo, v.fogMax = hi;
            else if (*s == ',' && number(++s, top) && !*s)
                v.fogMin = lo, v.fogMax = hi, v.fogMaxVal = top;
        }
        return v;
    }

    // Over the stage's own values (fogSetFogParms' arguments)
    void apply(float &minRange, float &maxRange, float &maxVal, float &far) const
    {
        if (farClip > 0.f)
            far = farClip;
        if (fogMax > 0.f)
            minRange = fogMin, maxRange = fogMax;
        if (fogMaxVal > 0.f)
            maxVal = fogMaxVal;
    }
};

// What a stage asks for at the match setup. The big map only when the match asks for it, WOTM_BIGMAP=1 (`envWanted`: MATCH bigmap=1,
// or the copy's environment, or a test run): then the gate, with the level patch's "view" (wotm::levelpatch::infoFor; nullptr when the
// stage has no patch with "bigMap" or "view"), else WOTM_BIGMAP_FARCLIP and WOTM_BIGMAP_FOG (`envView`). Without it every game, 64 or
// 128 MB, plays the stock stage, whatever its patch says, so one city can be a big map in the world's fights and stock everywhere else.
struct StageChoice
{
    bool wanted = false;
    View view;
};
inline StageChoice choose(const levelpatch::StageInfo *info, bool envWanted, const View &envView)
{
    StageChoice c;
    c.wanted = envWanted;
    if (!c.wanted)
        return c;
    const bool patchView = info && (info->farClip > 0.f || info->fogMax > 0.f || info->fogMaxVal > 0.f);
    if (patchView)
    {
        c.view.farClip = info->farClip;
        c.view.fogMin = info->fogMin;
        c.view.fogMax = info->fogMax;
        c.view.fogMaxVal = info->fogMaxVal;
    }
    else
        c.view = envView;
    return c;
}
}
