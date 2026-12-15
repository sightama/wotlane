// ABOUTME: Super maps (super map Phase 1): the big-map gate (g_wotmBigMap, g_wotmBigStage) behind wotm_bigmap.hpp's moved tables and stage
// ABOUTME: image. Armed at the match setup, it takes effect at the entry of Shell::LoadLevelFiles; a stock stage runs the game's own code.
//
// Only the server's copy (128 MB) has room for the tables; there a stage's level patch asks for them ("bigMap": true,
// mods/<mod>/levels/<STAGE>.json), or WOTM_BIGMAP=1 for a test run. The game thread latches the gate at the stage load's entry,
// before any of the tables is written for the stage: turning on moves what the retail tables hold onto the moved ones and points the
// net pointers (bm::kPointers) at the moved nets; turning off brings it back. While it is on, the translated game's remap sites
// (config/bigmap_sites.csv) form the moved tables' addresses.
//
// The stage image stays at 0xA00000: g_wotmBigStage (the three stage sites of config/bigmap_sites.csv) is never set. A stage image
// cannot be moved from its .PTR alone: the disc's lists leave out INTERACTIVE_STATE children, every collision path's node array and
// more (docs/investigacoes/2026-12-10/super-map-phase1/README.md, finding 3).
#include "../wotm_bigmap.hpp"
#include "../wotm_levelpatch.hpp"   // infoFor: a stage's big map settings
#include "../wotm_mods.hpp"         // kLevelFiles: the stage's file name

#include <iterator>

namespace wotm_bigmap
{
    namespace bm = wotm::bigmap;

    bm::Gate g_gate{PS2_RAM_SIZE};


    bool requested()
    {
        static const bool req = [] {
            const char *e = std::getenv("WOTM_BIGMAP");
            return e && std::strcmp(e, "1") == 0;
        }();
        return req;
    }

    // Match setup (userintMainDirect, next to the big-fight tables), for game level `level` (Shell::m_levelNum): its level patch's
    // "bigMap" (wotm::levelpatch::infoFor), or WOTM_BIGMAP=1 (bm::wanted). Returns false when the stage asks for the moved tables and
    // this runtime has no room for them: the match is refused.
    bool setStage(int level)
    {
        const char *stage = level > 0 && level < int(std::size(wotm::mods::kLevelFiles)) ? wotm::mods::kLevelFiles[level] : nullptr;
        if (g_gate.arm(bm::wanted(stage ? wotm::levelpatch::infoFor(stage) : nullptr, requested())))
            return true;
        std::fprintf(stderr, "[bigmap] ERROR: %s asks for a big map, which needs the moved tables' RAM (0x%07X..0x%07X, a 128 MB "
                             "runtime; have %u MB); refusing\n", stage ? stage : "the stage", bm::kBase, bm::kEnd, PS2_RAM_SIZE >> 20);
        return false;
    }

    // Game thread, entry of Shell::LoadLevelFiles
    void stageLoad(uint8_t *rdram)
    {
        switch (g_gate.onStageLoad())
        {
        case bm::Gate::kOn:
            bm::turnOn(rdram);
            std::fprintf(stderr, "[bigmap] on: %u Interactives, %u PedGroups, %u texIds, the path nets at 0x%07X\n", bm::kInteractiveSlots,
                         bm::kPedGroupSlots, bm::kTexIds, bm::kMonsterNet);
            break;
        case bm::Gate::kOff:
            bm::turnOff(rdram);
            std::fprintf(stderr, "[bigmap] off: the game's own tables\n");
            break;
        case bm::Gate::kNone:
            break;
        }
        g_wotmBigMap = g_gate.active;
    }
}
