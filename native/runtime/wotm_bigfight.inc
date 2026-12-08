// ABOUTME: Fights with more than 8 monsters (up to 16): the hooks behind wotm_bigfight.hpp's tables (32-file fileStatus, curve evaluators
// ABOUTME: kept apart from animMgrs, the 16th EnemyInfo row, AI costumes past m_costume). Every hook calls the game's own code in a fight of 8 or fewer.
//
// The fight's size is known at its setup (userintMainDirect: WOTM_MATCH, the same on every PC of a match), before its level loads.
// setFight() turns the tables on or off there; in an 8-monster fight they are off and the game runs its own code on its own RAM.
#include "../wotm_bigfight.hpp"

namespace wotm_bigfight
{
    namespace bf = wotm::bigfight;
    using Fn = PS2Runtime::RecompiledFunction;

    bf::Fight g_fight;   // on in a fight of more than 8 monsters: the file table, the evaluator copy, the 16th row, the costumes
    bool g_on = false;   // g_fight.on, for the hooks
    // Past-16 slots (D8 step 3): widened EnemyInfo/m_opponents hooks land in PR 2; until then the gate refuses slots past 16.
    constexpr bool kPast16WidenedTables = false;
    bf::Past16Gate g_past16{PS2_RAM_SIZE};

    bool past16Requested()
    {
        static const bool req = [] {
            const char *e = std::getenv("WOTM_PAST16");
            if (!e || std::strcmp(e, "1") != 0)
                return false;
            if (!bf::Past16Gate::hasRam(PS2_RAM_SIZE))
            {
                std::fprintf(stderr, "[bigfight] ERROR: WOTM_PAST16=1 requires 128 MB runtime RAM (have %u MB); refusing\n",
                             PS2_RAM_SIZE >> 20);
                return false;
            }
            return true;
        }();
        return req;
    }

    int maxMonsters(int players)
    {
        return bf::Past16Gate::tableCap(players, PS2_RAM_SIZE, past16Requested(), kPast16WidenedTables);
    }

    // Called by userintMainDirect with the fight's monster count and players (game slots 0..3). Returns false if refused.
    bool setFight(uint8_t *rdram, int monsters, int players)
    {
        g_fight.set(rdram, monsters);
        g_on = g_fight.on;
        if (!g_past16.arm(monsters, players, past16Requested(), kPast16WidenedTables))
        {
            std::fprintf(stderr, "[bigfight] ERROR: %d monsters (%d players) cannot be formed (past-16 cap %d, ram %u MB, constructed %d); refusing\n",
                         monsters, players, maxMonsters(players), PS2_RAM_SIZE >> 20, g_past16.constructed ? 1 : 0);
            return false;
        }
        if (g_on)
            std::fprintf(stderr, "[bigfight] %d monsters (%d players): 32-file table, curve evaluators apart, the 16th EnemyInfo row in its "
                                 "side buffer%s\n", monsters, players, g_past16.armed ? ", past-16 slots armed" : "");
        return true;
    }
    bool active() { return g_on; }
    bool past16Active() { return g_wotmSlotsPast16; }

    // the match setup writes m_costume[13..16] into the four borrowed Shell words: their own values are kept first
    void lendCostumeWords(uint8_t *rdram)
    {
        if (!g_on)
            return;
        g_fight.costumes.giveBack(rdram, wotm::sym::shellInfo);   // a fight whose load never reached InitPlayers
        g_fight.costumes = bf::CostumeLend{};
        g_fight.costumes.lend(rdram, wotm::sym::shellInfo);
    }
    // after the match setup wrote them: the fight's costumes, lent again around every later InitPlayers (a retry or rematch calls it in place)
    void keepCostumeWords(uint8_t *rdram)
    {
        if (g_on)
            g_fight.costumes.keep(rdram, wotm::sym::shellInfo);
    }
    void addFile(uint8_t *rdram, PS2Runtime *runtime, bf::Kind k, uint32_t addr, uint32_t size);

    // ---- the 27 file.cpp accessors ----
    Fn g_orig[27] = {};

    void ret(R5900Context *ctx, int32_t v)
    {
        SET_GPR_S32(ctx, 2, v);
        ctx->pc = GPR_U32(ctx, 31);
    }
    uint32_t a0(R5900Context *ctx) { return GPR_U32(ctx, 4); }
    uint32_t a1(R5900Context *ctx) { return GPR_U32(ctx, 5); }

    template <int K, typename Body>
    void hook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, Body body)
    {
        if (!g_on)
            return g_orig[K](rdram, ctx, runtime);
        body();
    }

#define WOTM_BF_HOOK(K, name, ...)                                                                                                     \
    void name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { hook<K>(rdram, ctx, runtime, [&] { __VA_ARGS__; }); }

    WOTM_BF_HOOK(0, texFilesLoaded, ret(ctx, bf::FileTable::count(rdram, bf::kTex)))
    WOTM_BF_HOOK(1, ngpFilesLoaded, ret(ctx, bf::FileTable::count(rdram, bf::kNgp)))
    WOTM_BF_HOOK(2, resFilesLoaded, ret(ctx, bf::FileTable::count(rdram, bf::kRes)))
    WOTM_BF_HOOK(3, nextNgp, ret(ctx, static_cast<int32_t>(bf::FileTable::loadAddr(rdram, bf::kNgp, PS2_RAM_SIZE))))
    WOTM_BF_HOOK(4, nextTex, ret(ctx, static_cast<int32_t>(bf::FileTable::loadAddr(rdram, bf::kTex, PS2_RAM_SIZE))))
    WOTM_BF_HOOK(5, nextRes, ret(ctx, static_cast<int32_t>(bf::FileTable::loadAddr(rdram, bf::kRes, PS2_RAM_SIZE))))
    WOTM_BF_HOOK(6, ngpAddr, ret(ctx, static_cast<int32_t>(bf::FileTable::addr(rdram, bf::kNgp, static_cast<int32_t>(a0(ctx))))))
    WOTM_BF_HOOK(7, texAddr, ret(ctx, static_cast<int32_t>(bf::FileTable::addr(rdram, bf::kTex, static_cast<int32_t>(a0(ctx))))))
    WOTM_BF_HOOK(8, resAddr, ret(ctx, static_cast<int32_t>(bf::FileTable::addr(rdram, bf::kRes, static_cast<int32_t>(a0(ctx))))))
    WOTM_BF_HOOK(9, genericName,
                 const int32_t i = static_cast<int32_t>(a0(ctx));
                 ret(ctx, i < bf::FileTable::count(rdram, bf::kNgp) ? static_cast<int32_t>(bf::FileTable::nameAddr(uint32_t(i))) : 0))
    WOTM_BF_HOOK(10, maxTexId, ret(ctx, bf::FileTable::max(rdram, bf::kMaxTexId, a0(ctx))))
    WOTM_BF_HOOK(11, maxTexAddr, ret(ctx, bf::FileTable::max(rdram, bf::kMaxTexAddr, a0(ctx))))
    WOTM_BF_HOOK(12, maxResAddr, ret(ctx, bf::FileTable::max(rdram, bf::kMaxResAddr, a0(ctx))))
    WOTM_BF_HOOK(13, setMaxTexId, bf::FileTable::setMax(rdram, bf::kMaxTexId, a0(ctx), uint16_t(a1(ctx))); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(14, setMaxTexAddr, bf::FileTable::setMax(rdram, bf::kMaxTexAddr, a0(ctx), uint16_t(a1(ctx))); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(15, setMaxResAddr, bf::FileTable::setMax(rdram, bf::kMaxResAddr, a0(ctx), uint16_t(a1(ctx))); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(16, idxOfAddr, ret(ctx, bf::FileTable::idxOfAddr(rdram, bf::kTex, a0(ctx))))
    WOTM_BF_HOOK(17, idxOfResAddr, ret(ctx, bf::FileTable::idxOfAddr(rdram, bf::kRes, a0(ctx))))
    WOTM_BF_HOOK(18, idxOfName, ret(ctx, bf::FileTable::idxOfName(rdram, a0(ctx))))
    WOTM_BF_HOOK(19, addNgp, addFile(rdram, runtime, bf::kNgp, a0(ctx), a1(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(20, addTex, addFile(rdram, runtime, bf::kTex, a0(ctx), a1(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(21, addRes, addFile(rdram, runtime, bf::kRes, a0(ctx), a1(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(22, addName, bf::FileTable::addName(rdram, a0(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(23, onlyNgp, bf::FileTable::only(rdram, bf::kNgp, a0(ctx), a1(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(24, onlyTex, bf::FileTable::only(rdram, bf::kTex, a0(ctx), a1(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(25, onlyRes, bf::FileTable::only(rdram, bf::kRes, a0(ctx), a1(ctx)); ctx->pc = GPR_U32(ctx, 31))
    WOTM_BF_HOOK(26, initBeforeDbLoad, bf::FileTable::clearMax(rdram); ctx->pc = GPR_U32(ctx, 31))
#undef WOTM_BF_HOOK

    void addFile(uint8_t *rdram, PS2Runtime *runtime, bf::Kind k, uint32_t addr, uint32_t size)
    {
        // a file that ended past the end of RAM wrapped to its bottom. The read guard below and the unzip's (zipInflateCodes,
        // wotm_overrides.cpp) stop such a load before it writes; this catches any other way a file gets registered. Stop rather than play on
        if (uint64_t(addr & 0x1FFFFFFFu) + size > PS2_RAM_SIZE)
        {
            std::fprintf(stderr, "[bigfight] ERROR: a file at 0x%07x (%u bytes) runs past the end of RAM (%u MB); stopping\n",
                         addr & 0x1FFFFFFFu, size, PS2_RAM_SIZE >> 20);
            runtime->requestStop();
            return;
        }
        if (bf::FileTable::add(rdram, k, addr, size))
            return;
        // a file the table can't hold would leave the loader's next address (and the drawing) without it: stop rather than play on
        if (bf::FileTable::count(rdram, k) + 1 >= int32_t(bf::kSlots))
            std::fprintf(stderr, "[bigfight] ERROR: fileStatus: a file past the 32nd (kind %u at 0x%07x); stopping\n", unsigned(k), addr);
        else   // its bytes stopped short (cdRead below lets no read onto the tables), but its rounded end, the next load address, reaches them
            std::fprintf(stderr, "[bigfight] ERROR: a file at 0x%07x (%u bytes) ends inside the big-fight tables at 0x%07x; stopping\n",
                         addr, size, bf::kBase);
        runtime->requestStop();
    }

    // Shell::LoadMonstersDB's next NGP slot (the 64 MB loader moves it above 32 MB): the table's in a big fight
    uint32_t nextNgpSlot(uint8_t *rdram, uint32_t retailSlot)
    {
        return g_on ? bf::FileTable::nextSlot(rdram, bf::kNgp) : retailSlot;
    }
    uint32_t ngpCount(uint8_t *rdram, uint32_t retailCount)
    {
        return g_on ? uint32_t(bf::FileTable::count(rdram, bf::kNgp)) : retailCount;
    }

    // ---- curve evaluators: copied at the first animationSetGlobal (before any 15th manager), used by animCurveEvaluate in a big fight
    Fn g_origSetGlobal = nullptr, g_origEval = nullptr, g_origAnimInit = nullptr;

    void animationSetGlobal(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_fight.capture(rdram);
        if (!g_fight.eval.valid)
            std::fprintf(stderr, "[bigfight] animEvalTable is not code at the first animationSetGlobal\n");
        g_origSetGlobal(rdram, ctx, runtime);
    }

    // animationInitGlobal clears animMgrs[0..13]; in a big fight 14..31 (the evaluator words) too
    void animationInitGlobal(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_origAnimInit(rdram, ctx, runtime);
        g_fight.afterAnimationInit(rdram);
    }

    void animCurveEvaluate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_on)
            return g_origEval(rdram, ctx, runtime);
        const uint16_t bits = FAST_READ16(GPR_U32(ctx, 4) & PS2_RAM_MASK);
        const uint32_t fn = g_fight.eval.evaluator(bits & 7u, (bits >> 3) & 7u), ra = GPR_U32(ctx, 31);
        if (!fn)
        {
            std::fprintf(stderr, "[bigfight] animCurveEvaluate: curve 0x%07x has no evaluator (type %u, data %u)\n", GPR_U32(ctx, 4),
                         bits & 7u, (bits >> 3) & 7u);
            ctx->f[0] = 0.0f;
            ctx->pc = ra;
            return;
        }
        // a tail call: a0, f12 and a2 (the curve, the time and the cache) as they came; the evaluator returns to our caller
        runtime->dispatchGuestBranch(rdram, ctx, fn, wotm::fn::animCurveEvaluate__FP15AnimCurveHeaderfPUs, ra,
                                     PS2Runtime::GuestBranchKind::IndirectCall, "bigfight curve");
    }

    // ---- the nine functions that compute EnemyInfo::s_info's base: the 16th row is in place while one runs. Every call in a big fight
    // swaps (not only with 16 fighters: the row index is the slot, and a stage may add slots), about 1.4 KB of copies each
    constexpr uint32_t kEnemyInfoUsers[9] = {
        wotm::fn::update__9EnemyInfo, wotm::fn::init__9EnemyInfo, wotm::fn::getInfo__9EnemyInfoR7MonsterT1,
        wotm::fn::getClosestMonster__7Monsterf, wotm::fn::getClosestMonster2D__7Monsterf, wotm::fn::getClosestMonsterWithLos__7Monsterf,
        wotm::fn::getClosestMonsterToOrientation__7Monsterff, wotm::fn::getClosestMonsterToPunch__7Monsterfff, wotm::fn::getLookAtTarget__7Monster};
    constexpr int kGetInfo = 2;
    Fn g_origEnemy[9] = {};

    // WOTM_BIGFIGHT_CHECK=1: after each EnemyInfo::update, the 16th row (slot 15, in its side buffer) against what the game computed for
    // the same pairs in the other rows (slot j's entry for slot 15): distance, ground distance and line of sight are symmetric. Slot
    // 14's pairs, all in the table, are the control. One [bigfight] check line every 300 updates; and the getInfo results rebased.
    struct PairCheck { uint32_t pairs = 0, dist = 0, dist2D = 0, los = 0; };
    PairCheck g_check16, g_check15;
    uint32_t g_checkUpdates = 0, g_rebased = 0;
    uint32_t infoAt(uint32_t row, uint32_t col) { return bf::kEnemyInfo + row * bf::kRowLen + 0x30u * (col > row ? col - 1 : col); }
    void checkPairs(uint8_t *rdram, uint32_t slot, PairCheck &out)
    {
        const uint32_t slots = std::min<uint32_t>(FAST_READ32(wotm::sym::shellGame + 0x1203D4u), 16u);
        for (uint32_t j = 0; j < slots; ++j)
        {
            if (j == slot)
                continue;
            const uint32_t mine = bf::RowSwap::rebase(infoAt(slot, j)), theirs = bf::RowSwap::rebase(infoAt(j, slot));
            ++out.pairs;
            out.dist += FAST_READ32(mine + 0xC) == FAST_READ32(theirs + 0xC);
            out.dist2D += FAST_READ32(mine + 0x10) == FAST_READ32(theirs + 0x10);
            out.los += FAST_READ32(mine + 0x20) == FAST_READ32(theirs + 0x20);
        }
    }
    void checkAfterUpdate(uint8_t *rdram)
    {
        static const bool on = [] { const char *e = std::getenv("WOTM_BIGFIGHT_CHECK"); return e && e[0] == '1'; }();
        if (!on || FAST_READ32(wotm::sym::shellGame + 0x1203D4u) < 16u)
            return;
        checkPairs(rdram, 15, g_check16);
        checkPairs(rdram, 14, g_check15);
        if (++g_checkUpdates % 300u)
            return;
        std::fprintf(stderr, "[bigfight] check: slot 15 (side row) %u pairs: dist %u, dist2D %u, los %u equal to the other side; slot 14 (control) "
                             "%u pairs: dist %u, dist2D %u, los %u; getInfo results rebased %u\n", g_check16.pairs, g_check16.dist,
                     g_check16.dist2D, g_check16.los, g_check15.pairs, g_check15.dist, g_check15.dist2D, g_check15.los, g_rebased);
        g_check16 = g_check15 = PairCheck{};
        g_rebased = 0;
    }

    template <int K>
    void enemyInfoUser(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_on)
            return g_origEnemy[K](rdram, ctx, runtime);
        const uint32_t ra = GPR_U32(ctx, 31);
        {
            const bf::RowSwap::Scope inPlace(g_fight.rows, rdram);
            g_origEnemy[K](rdram, ctx, runtime);
        }
        if (ctx->pc != ra)
            std::fprintf(stderr, "[bigfight] EnemyInfo user 0x%06x left at pc 0x%06x, not its return 0x%06x: the 16th row may be out of place\n",
                         kEnemyInfoUsers[K], ctx->pc, ra);
        else if (K == kGetInfo && g_fight.rows.depth == 0)   // its callers read the Info after the row went back: one in the 16th row is read from the side buffer
        {
            const uint32_t v0 = GPR_U32(ctx, 2), rebased = bf::RowSwap::rebase(v0);
            g_rebased += rebased != v0;
            SET_GPR_U32(ctx, 2, rebased);
        }
        else if (K == 0)   // EnemyInfo::update
            checkAfterUpdate(rdram);
    }

    // ---- InitPlayers is the last reader of the borrowed costume words
    Fn g_origInitPlayers = nullptr;
    void initPlayers(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_on)   // still lent from the match setup on the first; lent again on a retry or rematch
            g_fight.costumes.lendAgain(rdram, wotm::sym::shellInfo);
        g_origInitPlayers(rdram, ctx, runtime);
        g_fight.costumes.giveBack(rdram, wotm::sym::shellInfo);
    }

    // ---- sceCdRead(lsn, sectors, buf, mode): every disc file the game loads goes through it. In a big fight a read onto the tables'
    // page (the fight's file table and 16th row would be gone) or past the end of RAM (the address would wrap) is refused before its
    // bytes land and the runtime stops. The read reports success, so the game's read loops (fileReadf retries a failed read forever)
    // return to where the stop takes effect.
    Fn g_origCdRead = nullptr;

    void cdRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t sectors = GPR_U32(ctx, 5), buf = GPR_U32(ctx, 6);
        const bool tables = bf::readReachesTables(buf, sectors), past = bf::readPastRam(buf, sectors, PS2_RAM_SIZE);
        if (!g_on || (!tables && !past))
        {
            g_origCdRead(rdram, ctx, runtime);
            return;
        }
        if (tables)
            std::fprintf(stderr, "[bigfight] ERROR: a disc read of %u sectors into 0x%07x would overwrite the big-fight tables at 0x%07x; "
                                 "stopping\n", sectors, buf & bf::kRamMask, bf::kBase);
        else   // the address would wrap to the bottom of RAM
            std::fprintf(stderr, "[bigfight] ERROR: a disc read of %u sectors into 0x%07x runs past the end of RAM (%u MB); stopping\n",
                         sectors, buf & 0x1FFFFFFFu, PS2_RAM_SIZE >> 20);
        runtime->requestStop();
        ret(ctx, 1);
    }

    // ---- D8 step 3: native table at 24 (kExtraSlots, kExtraMonsters, kExtraInteractives) ----
    // 1) Startup constructor (ps2___7TheGame): only in a 128 MB runtime, construct kExtraSlots[0..7] with ps2___7Monster.
    // 2) TheGame::InitBeforeDbLoad: on the game thread before slot 0 forms, latch g_wotmSlotsPast16 and, when active, run
    //    Monster::initBeforeDbLoad on kExtraSlots[0..7] and zero kExtraMonsters[0..7] and kExtraInteractives[0..7].
    // 3) ShellSound::resetShellSoundFlags: on the game thread after fight teardown, clear g_wotmSlotsPast16.
    Fn g_origTheGameCtor = nullptr, g_origGameInitBeforeDbLoad = nullptr, g_origResetShellSoundFlags = nullptr;

    void theGameCtor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = GPR_U32(ctx, 31);
        const bool entry = ctx->pc == wotm::fn::x__7TheGame;
        g_origTheGameCtor(rdram, ctx, runtime);
        if (!entry || !past16Requested() || g_past16.constructed)
            return;
        if (ctx->pc != ra)
        {
            std::fprintf(stderr, "[bigfight] ERROR: TheGame ctor left at pc 0x%06x, not return 0x%06x; kExtraSlots not constructed\n",
                         ctx->pc, ra);
            return;
        }
        if (!runtime->lookupFunction(wotm::fn::x__7Monster))
        {
            std::fprintf(stderr, "[bigfight] ERROR: ps2___7Monster missing; cannot construct kExtraSlots\n");
            return;
        }
        const uint32_t sp = GPR_U32(ctx, 29) & bf::kRamMask;
        constexpr uint32_t kScratch = 0x200u;
        uint8_t savedStack[kScratch];
        const bool keepStack = sp >= kScratch && sp <= PS2_GUEST_RAM_SIZE;
        if (keepStack)
            std::memcpy(savedStack, rdram + sp - kScratch, kScratch);
        for (uint32_t i = 0; i < bf::kExtraSlotCount; ++i)
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::x__7Monster, {bf::kExtraSlots + i * bf::kSlotStride});
        if (keepStack)
            wotm::guestmem::copy(rdram, sp - kScratch, savedStack, kScratch);
        g_past16.constructed = true;
    }

    void gameInitBeforeDbLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == wotm::fn::InitBeforeDbLoad__7TheGame)
        {
            g_wotmSlotsPast16 = g_past16.onInitBeforeDbLoad();
            // Run on entry: TheGame::InitBeforeDbLoad has an indirect switch jump (jr $a0 at 0x136a70), so dispatchGuestBranch
            // unwinds to the outer loop and never returns to a post-call tail here. Monster::initBeforeDbLoad touches only *this.
            if (g_wotmSlotsPast16)
            {
                for (uint32_t i = 0; i < bf::kExtraSlotCount; ++i)
                    wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::initBeforeDbLoad__7Monster, {bf::kExtraSlots + i * bf::kSlotStride});
                bf::clearExtraArrays(rdram);
            }
        }
        g_origGameInitBeforeDbLoad(rdram, ctx, runtime);
    }

    void resetShellSoundFlags(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = GPR_U32(ctx, 31);
        const bool entry = ctx->pc == wotm::fn::resetShellSoundFlags__10ShellSound;
        g_origResetShellSoundFlags(rdram, ctx, runtime);
        if (!entry)
            return;
        if (ctx->pc != ra)
            std::fprintf(stderr, "[bigfight] ERROR: resetShellSoundFlags left at pc 0x%06x, not return 0x%06x\n", ctx->pc, ra);
        g_wotmSlotsPast16 = g_past16.onTeardown();
    }

    // After the 64 MB loader, the mods' sceCdRead and every other hook on these functions: these wrap theirs
    void install(PS2Runtime &runtime)
    {
        (void)past16Requested();   // log refusal early if WOTM_PAST16=1 in a 64 MB runtime
        struct Hook { uint32_t addr; Fn fn; };
        const Hook files[27] = {
            {wotm::fn::getTexFilesLoaded__Fv, &texFilesLoaded}, {wotm::fn::getNgpFilesLoaded__Fv, &ngpFilesLoaded},
            {wotm::fn::getResFilesLoaded__Fv, &resFilesLoaded}, {wotm::fn::getNextNgpLoadAddr__Fv, &nextNgp},
            {wotm::fn::getNextTexLoadAddr__Fv, &nextTex}, {wotm::fn::getNextResLoadAddr__Fv, &nextRes},
            {wotm::fn::getNgpAddr__Fi, &ngpAddr}, {wotm::fn::getTexAddr__Fi, &texAddr}, {wotm::fn::getResAddr__Fi, &resAddr},
            {wotm::fn::getGenericName__Fi, &genericName}, {wotm::fn::getMaxTexId__Fi, &maxTexId}, {wotm::fn::getMaxTexAddr__Fi, &maxTexAddr},
            {wotm::fn::getMaxResAddr__Fi, &maxResAddr}, {wotm::fn::setMaxTexId__FiUs, &setMaxTexId},
            {wotm::fn::setMaxTexAddr__FiUs, &setMaxTexAddr}, {wotm::fn::setMaxResAddr__FiUs, &setMaxResAddr},
            {wotm::fn::getIdxOfAddr__FPc, &idxOfAddr}, {wotm::fn::getIdxOfResAddr__FPc, &idxOfResAddr}, {wotm::fn::getIdxOfName__FPc, &idxOfName},
            {wotm::fn::fileAddNgpFile__FPci, &addNgp}, {wotm::fn::fileAddTexFile__FPci, &addTex}, {wotm::fn::fileAddResFile__FPci, &addRes},
            {wotm::fn::fileAddName__FPc, &addName}, {wotm::fn::fileOnlyNgpFile__FPci, &onlyNgp}, {wotm::fn::fileOnlyTexFile__FPci, &onlyTex},
            {wotm::fn::fileOnlyResFile__FPci, &onlyRes}, {wotm::fn::fileInitBeforeDbLoad__Fv, &initBeforeDbLoad},
        };
        for (int k = 0; k < 27; ++k)
            if ((g_orig[k] = runtime.lookupFunction(files[k].addr)))
                runtime.registerFunction(files[k].addr, files[k].fn);
        if ((g_origSetGlobal = runtime.lookupFunction(wotm::fn::animationSetGlobal__FP9_hierheadi)))
            runtime.registerFunction(wotm::fn::animationSetGlobal__FP9_hierheadi, &animationSetGlobal);
        if ((g_origAnimInit = runtime.lookupFunction(wotm::fn::animationInitGlobal__Fv)))
            runtime.registerFunction(wotm::fn::animationInitGlobal__Fv, &animationInitGlobal);
        if ((g_origEval = runtime.lookupFunction(wotm::fn::animCurveEvaluate__FP15AnimCurveHeaderfPUs)))
            runtime.registerFunction(wotm::fn::animCurveEvaluate__FP15AnimCurveHeaderfPUs, &animCurveEvaluate);
        const Fn users[9] = {&enemyInfoUser<0>, &enemyInfoUser<1>, &enemyInfoUser<2>, &enemyInfoUser<3>, &enemyInfoUser<4>,
                             &enemyInfoUser<5>, &enemyInfoUser<6>, &enemyInfoUser<7>, &enemyInfoUser<8>};
        for (int k = 0; k < 9; ++k)
            if ((g_origEnemy[k] = runtime.lookupFunction(kEnemyInfoUsers[k])))
                runtime.registerFunction(kEnemyInfoUsers[k], users[k]);
        if ((g_origInitPlayers = runtime.lookupFunction(wotm::fn::InitPlayers__5Shell)))
            runtime.registerFunction(wotm::fn::InitPlayers__5Shell, &initPlayers);
        if ((g_origCdRead = runtime.lookupFunction(wotm::fn::sceCdRead)))
            runtime.registerFunction(wotm::fn::sceCdRead, hostLeaf<cdRead>);
        if ((g_origTheGameCtor = runtime.lookupFunction(wotm::fn::x__7TheGame)))
            runtime.registerFunction(wotm::fn::x__7TheGame, &theGameCtor);
        if ((g_origGameInitBeforeDbLoad = runtime.lookupFunction(wotm::fn::InitBeforeDbLoad__7TheGame)))
            runtime.registerFunction(wotm::fn::InitBeforeDbLoad__7TheGame, &gameInitBeforeDbLoad);
        if ((g_origResetShellSoundFlags = runtime.lookupFunction(wotm::fn::resetShellSoundFlags__10ShellSound)))
            runtime.registerFunction(wotm::fn::resetShellSoundFlags__10ShellSound, &resetShellSoundFlags);
    }
}
