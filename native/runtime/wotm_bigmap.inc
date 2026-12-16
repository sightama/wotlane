// ABOUTME: Super maps (super map Phase 1): the big-map gate (g_wotmBigMap, g_wotmBigStage) behind wotm_bigmap.hpp's moved tables and stage
// ABOUTME: image. Armed at the match setup, it takes effect at the entry of Shell::LoadLevelFiles; a stock stage runs the game's own code.
//
// Only the server's copy (128 MB) has room for the tables; there a stage's level patch asks for them ("bigMap": true,
// mods/<mod>/levels/<STAGE>.json), or WOTM_BIGMAP=1 for a test run. The game thread latches the gate at the stage load's entry,
// before any of the tables is written for the stage: turning on moves what the retail tables hold onto the moved ones and points the
// net pointers (bm::kPointers) at the moved nets; turning off brings it back. While it is on, the translated game's remap sites
// (config/bigmap_sites.csv) form the moved tables' addresses.
//
// The stage image stays at 0xA00000: g_wotmBigStage (its three sites, and dbInitDbTapped's relocation) is never set. A stage image
// cannot be moved from its .PTR alone: the disc's lists leave out INTERACTIVE_STATE children, every collision path's node array and
// more (docs/investigacoes/2026-12-10/super-map-phase1/README.md, finding 3); relocateStage and relocateTree cover the first two.
#include "../wotm_bigmap.hpp"
#include "../wotm_fileview.hpp"
#include "../wotm_levelpatch.hpp"   // infoFor: a stage's big map settings
#include "../wotm_mods.hpp"         // kLevelFiles: the stage's file name

#include <iterator>

namespace wotm_bigmap
{
    namespace bm = wotm::bigmap;

    bm::Gate g_gate{PS2_RAM_SIZE};

    // Guest RAM as wotm::FileView reads it (0 past the runtime's RAM)
    struct GuestRam
    {
        const uint8_t *p;
        template <typename T> T rd(uint32_t a) const
        {
            T v{};
            if (uint64_t(a) + sizeof(T) <= PS2_RAM_SIZE)
                std::memcpy(&v, p + a, sizeof(T));
            return v;
        }
        uint8_t u8(uint32_t a) const { return rd<uint8_t>(a); }
        uint16_t u16(uint32_t a) const { return rd<uint16_t>(a); }
        uint32_t u32(uint32_t a) const { return rd<uint32_t>(a); }
    };
    bm::View g_view;   // the stage's draw distance and fog, set with the gate at the match setup
    bool g_stageMoved = false;   // this stage load's image was moved (dbInitDbTapped)

    bool requested()
    {
        static const bool req = [] {
            const char *e = std::getenv("WOTM_BIGMAP");
            return e && std::strcmp(e, "1") == 0;
        }();
        return req;
    }

    // Match setup (userintMainDirect, next to the big-fight tables), for game level `level` (Shell::m_levelNum): its level patch's
    // "bigMap" and "view" (wotm::levelpatch::infoFor), or WOTM_BIGMAP=1 and its variables (bm::choose). Returns false when the stage
    // asks for the moved tables and this runtime has no room for them: the match is refused.
    bool setStage(int level)
    {
        const char *stage = level > 0 && level < int(std::size(wotm::mods::kLevelFiles)) ? wotm::mods::kLevelFiles[level] : nullptr;
        const bm::View env = requested() ? bm::View::parse(std::getenv("WOTM_BIGMAP_FARCLIP"), std::getenv("WOTM_BIGMAP_FOG")) : bm::View{};
        const bm::StageChoice c = bm::choose(stage ? wotm::levelpatch::infoFor(stage) : nullptr, requested(), env);
        g_view = c.view;
        if (c.wanted && (g_view.farClip > 0.f || g_view.fogMax > 0.f || g_view.fogMaxVal > 0.f))
            std::fprintf(stderr, "[bigmap] the stage's view: far clip %.0f, fog %.0f..%.0f (top %.0f; 0 keeps the stage's)\n",
                         g_view.farClip, g_view.fogMin, g_view.fogMax, g_view.fogMaxVal);
        if (g_gate.arm(c.wanted))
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
        g_stageMoved = false;
    }

    // exit(0) of texmResRelocate's VRAM check (bm::skipsExit): returns to the loop while the gate is on; any other exit runs
    PS2Runtime::RecompiledFunction g_origExit = nullptr;
    bool g_resAbortLogged = false;

    void exitTapped(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::exit && bm::skipsExit(GPR_U32(ctx, 31), g_wotmBigMap))
        {
            if (!g_resAbortLogged)
                std::fprintf(stderr, "[bigmap] the stage's .RTX resident textures pass the PS2's 4 MB of VRAM: going on (native drawing)\n");
            g_resAbortLogged = true;
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        g_origExit(rdram, ctx, runtime);
    }

    // fogSetFogParms / fogSetTODFogParms(float minR, float maxR, float maxV, float farClip, int r, int g, int b): with the gate on,
    // the super map's draw distance and fog (g_view) replace the stage's in $f12..$f15
    PS2Runtime::RecompiledFunction g_origFogSet = nullptr, g_origFogSetTod = nullptr;

    void fogSetTapped(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool entry = ctx->pc == wotm::fn::fogSetFogParms__Fffffiii || ctx->pc == wotm::fn::fogSetTODFogParms__Fffffiii;
        if (entry && g_wotmBigMap)
            g_view.apply(ctx->f[12], ctx->f[13], ctx->f[14], ctx->f[15]);
        (ctx->pc == wotm::fn::fogSetTODFogParms__Fffffiii ? g_origFogSetTod : g_origFogSet)(rdram, ctx, runtime);
    }

    // dbInitDb(db, vram) of the stage under g_wotmBigStage: LoadLevelDB inflated the image at bm::kStage and the game never moves a
    // stage's pointers, so its header roots and its .PTR's pointer list move here first (bm::relocateStage), then the child slots
    // that list leaves out (bm::relocateTree). dbsRelocateFileZero, the call right before, read the .PTR at the next texture load
    // address. Acted on at the entry, once per stage load (the menus' and the load screen's dbInitDb get 0xA00000 and pass through)
    PS2Runtime::RecompiledFunction g_origDbInitDb = nullptr;

    void dbInitDbTapped(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::dbInitDb__FP9_dbheader10_vramAddrs && g_wotmBigStage && !g_stageMoved && GPR_U32(ctx, 4) == bm::kStage)
        {
            g_stageMoved = true;
            const GuestRam ram{rdram};
            const wotm::FileView<GuestRam> files(ram);
            const uint32_t img = files.addr(1, 0), end = files.addr(1, 1), list = files.addr(0, files.count(0));
            const uint32_t moved = img == bm::kStage && end > img ? bm::relocateStage(rdram, img, end - img, list, PS2_RAM_SIZE) : 0;
            if (moved)
            {
                const uint32_t slots = bm::relocateTree(rdram, img, end - img, PS2_RAM_SIZE);   // what the .PTR leaves out
                std::fprintf(stderr, "[bigmap] the stage image at 0x%07X..0x%07X: %u pointers moved from 0xA00000, and %u child slots "
                                     "the .PTR leaves out\n", img, end, moved, slots);
            }
            else
            {
                std::fprintf(stderr, "[bigmap] ERROR: the stage image at 0x%07X..0x%07X could not be moved (pointer list at 0x%07X); "
                                     "stopping\n", img, end, list);
                runtime->requestStop();
            }
        }
        g_origDbInitDb(rdram, ctx, runtime);
    }

    // MemoryStack::clear(this) of the global stack (MemoryStack::global, before each fight's database load, TheGame::InitBeforeDbLoad):
    // its start and end become the pool for the fight to come (bm::memStackPool: 1 MB above the layout while the gate is armed or on,
    // the retail 512 KB otherwise), and clear rebuilds low, mark and the high end from them. Stock fights keep the retail pool
    PS2Runtime::RecompiledFunction g_origMemClear = nullptr;
    bool g_bigPool = false;

    void memClearTapped(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::clear__11MemoryStack && GPR_U32(ctx, 4) == wotm::sym::x_11MemoryStack_global)
        {
            const bool big = g_gate.armed || g_gate.active;
            const bm::Pool pool = bm::memStackPool(big);
            const uint32_t self = wotm::sym::x_11MemoryStack_global;
            wotm::guestmem::put<uint32_t>(rdram, self + 0x0, pool.start);   // start
            wotm::guestmem::put<uint32_t>(rdram, self + 0xC, pool.end);     // end
            if (big != g_bigPool)
                std::fprintf(stderr, "[bigmap] the global memory stack: %u KB at 0x%07X\n", (pool.end - pool.start) >> 10, pool.start);
            g_bigPool = big;
            wotm_bigfight::g_memPool = big;
        }
        g_origMemClear(rdram, ctx, runtime);
    }

    // whether the global memory stack is on the big-map pool (the rollback snapshot keeps it then: wotm_rollback.inc)
    bool bigPool() { return g_bigPool; }

    void install(PS2Runtime &runtime)
    {
        if ((g_origMemClear = runtime.lookupFunction(wotm::fn::clear__11MemoryStack)))
            runtime.registerFunction(wotm::fn::clear__11MemoryStack, &memClearTapped);
        if ((g_origDbInitDb = runtime.lookupFunction(wotm::fn::dbInitDb__FP9_dbheader10_vramAddrs)))
            runtime.registerFunction(wotm::fn::dbInitDb__FP9_dbheader10_vramAddrs, &dbInitDbTapped);
        if ((g_origExit = runtime.lookupFunction(wotm::fn::exit)))
            runtime.registerFunction(wotm::fn::exit, &exitTapped);
        if ((g_origFogSet = runtime.lookupFunction(wotm::fn::fogSetFogParms__Fffffiii)))
            runtime.registerFunction(wotm::fn::fogSetFogParms__Fffffiii, &fogSetTapped);
        if ((g_origFogSetTod = runtime.lookupFunction(wotm::fn::fogSetTODFogParms__Fffffiii)))
            runtime.registerFunction(wotm::fn::fogSetTODFogParms__Fffffiii, &fogSetTapped);
    }
}
