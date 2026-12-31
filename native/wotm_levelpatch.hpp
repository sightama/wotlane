// ABOUTME: Level patches (mods/<mod>/levels/<STAGE>.json, MODS.md "Level patches"), pure part: applies a parsed patch to the stage
// ABOUTME: image in guest RAM (objects, props, peds, grid, walls, clear, net cuts), as tools/lvl.py patch does.
#pragma once
#include "wotm_json.hpp"
#include "wotm_scene_objects.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Defined in wotm_levelpatch.cpp, compiled on its own with strict float rules like wotm_stagemap.cpp: what it computes is written to
// guest RAM, so every build and every machine must get the same bits. Link wotm_levelpatch.cpp, wotm_json.cpp and wotm_detmath.cpp.
namespace wotm::levelpatch
{
constexpr uint32_t kBase = 0xA00000u;          // the stage image (file zero), as linked and relocated at dbInitDb entry
constexpr uint32_t kNgpCeiling = 0x1F10000u;   // end of the region of the stage's NGP and the menu
// The arena for new nodes: 4 MB right under the big-fight tables' page (wotm_bigfight.hpp kBase = 0x3BFE000), at the same address in
// every build (64 MB games and the 128 MB server copy), so every peer writes the same pointers. 4 MB, not upstream's 8, so a 16-monster
// fight's files (CENTRAL: up to 0x3460100) end under it; the 128 MB copy puts a file that would start past 0x37FE000 above the 64 MB
// layout (wotm_bigfight.hpp kSpillMargin), so its load reaches the arena exactly when the games' does. The runtime refuses a patch when the
// stage's loads reach it.
constexpr uint32_t kArenaSize = 0x400000u, kArena = 0x3BFE000u - kArenaSize, kArenaEnd = kArena + kArenaSize;
// The big arena: 16 MB above the 64 MB layout, ending at the super map's moved tables (wotm_bigmap.hpp kBase = 0x7E00000), used only
// while the big-map gate is active on a runtime with the RAM (the 128 MB server copy). Spilled files stop under it (wotm_bigfight.hpp
// kSpillLimit). docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md
constexpr uint32_t kBigArenaSize = 0x1000000u, kBigArenaEnd = 0x7E00000u, kBigArena = kBigArenaEnd - kBigArenaSize;
// The Interactives table's slots the copies and props may fill: the game's 1024, or the moved table's 2048 behind the gate
// (wotm_bigmap.hpp kInteractiveSlots)
constexpr int64_t kInteractives = 1024, kBigInteractives = 2048;
struct Arena { uint32_t base, end; };
// The arena a patch writes: the big one when the gate is active and `ramSize` (the runtime's guest RAM) holds it, else the 4 MB one
constexpr Arena arenaFor(bool bigMap, uint32_t ramSize)
{
    return bigMap && ramSize >= kBigArenaEnd ? Arena{kBigArena, kBigArenaEnd} : Arena{kArena, kArenaEnd};
}

// The game's scene objects (CsPool::m_csPool): 1024 _cs shared by the stage's pickups, the monsters, the HUD, and what a fight
// makes (debris, thrown cars, weapons, power-ups). An empty pool hands out none: a monster then is not drawn and nothing hits it.
// What each stock stage leaves free and uses in a fight is measured in wotm_scene_objects.hpp. tools/lvl.py reads that table and
// has the same numbers (CS_POOL, CS_PER_MONSTER) and the same warning (cs_room_warning).
constexpr int kCsPool = 1024;
constexpr double kCsPerMonster = 7.6;   // measured: 16 monsters on CENTRAL leave 61 fewer free than 8 (689 against 750)
// The free scene objects: CsPool::m_inactiveList at `head` (CsNode: cs@0, next@4) walked from the head's next to the head, whose
// cs is 0. Reads `ram` (ramMask + 1 bytes) only: a pointer is taken with its segment bits off, and one whose node would not fit in
// RAM ends the count; a loop that never comes back stops it at kCsPool.
int csFree(const uint8_t *ram, uint32_t ramMask, uint32_t head);
// The fight's monsters at its first frame: the entries of TheGame's monster table that hold one (0 is an empty seat; the runtime's
// other readers of the table skip 0 too), and of those the ones whose Monster::m_cs is 0. A pointer whose monster would not fit in
// RAM is none.
struct FightMonsters
{
    int monsters = 0, without = 0;
};
FightMonsters csMonsters(const uint8_t *ram, uint32_t ramMask, const std::vector<uint32_t> &entries);
// The stage's row of kStageScene, or nullptr for a stage that was not measured (a custom one)
const StageScene *stageScene(const std::string &stage);
// What a fight on the stage needs free at its first frame: its peak rounded up to 50, never more than the stock stage leaves free
int csFightReserve(const StageScene &s);
// The warning for a map that leaves a fight too few scene objects, or "" while `free` (left at the fight's first frame) keeps the
// stage's csFightReserve and every monster got one. `without`: monsters that got none; `pickupsAdded`: Result::pickupsAdded.
std::string csRoomWarning(const std::string &stage, const std::string &mod, int free, int monsters, int without, int64_t pickupsAdded);

// The traffic and pedestrian path nets (PathNet::fodder and ::ped) in guest RAM, which the patch cuts around each moved, turned or
// copied collision box; 0 = no net
struct Nets { uint32_t fodder = 0, ped = 0; };

// Reads a file from a prop model folder (<mod>/props/<model>/<file>, case-insensitive) into `out`; false when missing.
using PropReadFn = std::function<bool(const std::string &model, const std::string &file, std::vector<uint8_t> &out)>;

// Stage texture and VRAM bin info for "props" (the runtime reads them from FileView / texAllBins; golden and tests fill them from
// the stage's .TEX). When texInfoAddr is nonzero, own-texture packets get their bin bits and texInfo[id] is populated.
struct PropEnv
{
    std::string stage;                                        // stage name (e.g. "CENTRAL")
    std::string baseStage;                                    // optional base stage for a custom stage (empty = stage)
    std::string modName;                                      // mod folder name (for skipped-model messages)
    PropReadFn readFile;                                      // reads <mod>/props/<model>/<file>
    std::vector<uint32_t> texIds;                             // texIds in the stage's .TEX
    std::array<std::pair<uint32_t, uint32_t>, 15> bins{};     // VRAM bins: {count, bytes} (texAllBins)
    // First free texId for own textures (0: max(texIds) + 1). Assumes no .TEX/.RTX loads later during the same stage.
    uint32_t nextOwnTex = 0;
    uint32_t texInfoAddr = 0;                                 // guest address of texInfo[1000] (0: skip texInfo and packet bin bits)
};

// Own texture placed by "props", handed back to the runtime so wotmPropTexture can map texId to the PNG next to prop.json.
struct OwnTex
{
    uint32_t texId = 0, w = 0, h = 0;
    std::string model, png;
};

struct Options
{
    bool shallow = false;     // WOTM_LEVELPATCH_SHALLOW: a copy shares all but the handle and the top state pair (diagnostic)
    bool pedReport = false;   // emit pedReport even when the patch has no "peds" (WOTM_LEVELPATCH=2)
    Nets nets;
    PropEnv props;
    bool bigMap = false;                    // the big-map gate is active for this load (the big arena and 2048 Interactives, arenaFor)
    uint32_t ramSize = 0;                   // the guest RAM `ram` holds, a power of two (0: the build's, guestmem::kRamMask + 1)
};

struct Result
{
    bool loaded = false;                    // the image at kBase has a collision grid; false: nothing was applied
    std::map<std::string, int> stats;       // the counts lvl.py patch prints ("moved 2, copies 1, ...")
    std::vector<std::string> log;           // a line per skipped entry or part, the grid/walls/clear lines, the net cuts
    std::vector<std::string> pathLines;     // a line per collision path redone (WOTM_LEVELPATCH=2)
    std::string before, after;              // the collision check of the whole grid before and after the patch
    std::vector<uint32_t> wraps;            // the GROUPs the copies made: child 0 is the original, the others its copies
    std::vector<uint32_t> hpNodes;          // the DESTRUCTIBLEs "hp" set
    int64_t pickupsAdded = 0;               // pickups after the patch less before (each one scene object at load, kCsPool)
    std::vector<OwnTex> ownTex;             // own textures placed by "props" (for wotmPropTexture)
    uint32_t arena = kArena;                // the arena this load used (arenaFor)
    uint32_t arenaTop = kArena;             // the arena's first free byte
};

// texIds of the loaded stage .TEX (file 0 in FileView) and the largest texId across all loaded .TEX and .RTX files in guest RAM
// (both retail 14-slot fileStatus and bigfight 32-slot FileTable). Used by the runtime to populate PropEnv::texIds and nextOwnTex.
std::vector<uint32_t> loadedTexIds(const uint8_t *ram);
uint32_t maxLoadedTexId(const uint8_t *ram);

// Applies `patch` (a parsed levels/<STAGE>.json) to the stage image at kBase in `ram` (the runtime's guest RAM, or a buffer of the
// 64 MB layout in the tests). Allocations start at the arena (arenaFor); every byte from it to the end of arenaTop's 4 KB page is written
// (zero where no node is), so what an earlier load left there never shows; the bytes past that page are left as they were. Never
// throws: a refused part is a log line.
Result apply(uint8_t *ram, const json::Value &patch, const Options &opt = {});

// What the big map (native/wotm_bigmap.hpp, WOTM_BIGMAP) takes from a stage's patch, decided at match setup, before the stage loads:
// the top-level "bigMap": true (the stage wants the moved tables) and "view": {"farClip": n, "fog": [min, max], "fogMaxVal": n}. The
// distances are world units, the values fogSetFogParms takes (minRange, maxRange); fogMaxVal is the fog's top value, 1 to 255. A
// field left at 0 keeps the stage's own value; the fog is a pair, set when fogMax is over 0 (fogMin may be 0: a fog from the camera
// out). lvl.py and the level editor ignore these keys.
struct StageInfo { bool bigMap = false; float farClip = 0, fogMin = 0, fogMax = 0, fogMaxVal = 0; };
// A patch that asks for the big map ("bigMap": true) applies only to a load with the big map on (the match asked for it, WOTM_BIGMAP=1,
// and the gate armed): otherwise the stage loads stock, so a 64 MB game, a lobby of its own and offline play never take its copies.
// A patch that asks for nothing applies to every load.
inline bool appliesTo(const StageInfo &info, bool bigMapOn) { return !info.bigMap || bigMapOn; }
// Reads those keys from a parsed patch: false when it has neither. A value out of range, checked as the float the gate gets (a farClip
// not over 0, a fog whose min is not under its max, a fogMaxVal that is not a whole number from 1 to 255, a "bigMap" that is not true
// or false) stays 0 and adds a line to `why`. Pure: no guest RAM, no file.
bool stageInfo(const json::Value &patch, StageInfo &out, std::vector<std::string> &why);
// The runtime's lookup (native/runtime/wotm_levelpatch.inc): the info of <mod>/levels/<stage>.json, read now from the mods scanned at
// boot (every PC of a match reads the same bytes), or nullptr when no mod has a patch for the stage or the patch has neither key.
// Game thread; the pointer stays valid until the next call.
const StageInfo *infoFor(const char *stage);
}
