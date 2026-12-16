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
    bool g_memPool = false;   // the global memory stack is on the big-map pool (wotm_bigmap.inc memClearTapped sets it): reads into it are the game's
    // Past-16 slots (D8 step 3/4): EnemyInfo [30][29], Ai::m_opponents (15 nearest), Past16Costumes (29 AI-path entries),
    // and ExtraHighlights (slots 16..29) hooks are active.
    constexpr bool kPast16WidenedTables = true;
    bf::Past16Gate g_past16{PS2_RAM_SIZE};
    bf::Past16Costumes g_past16Costumes;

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
            g_past16Costumes.reset();
            std::fprintf(stderr, "[bigfight] ERROR: %d monsters (%d players) cannot be formed (past-16 cap %d, ram %u MB, constructed %d); refusing\n",
                         monsters, players, maxMonsters(players), PS2_RAM_SIZE >> 20, g_past16.constructed ? 1 : 0);
            return false;
        }
        if (!g_past16.armed)
            g_past16Costumes.reset();
        if (g_on)
            std::fprintf(stderr, "[bigfight] %d monsters (%d players): 32-file table, curve evaluators apart, the 16th EnemyInfo row in its "
                                 "side buffer%s\n", monsters, players, g_past16.armed ? ", past-16 slots armed" : "");
        return true;
    }
    bool active() { return g_on; }
    bool past16Armed() { return g_past16.armed; }
    bool past16Active() { return g_wotmSlotsPast16; }

    void setPast16Costumes(const uint32_t *ais, int count)
    {
        if (g_past16.armed)
            g_past16Costumes.setPlay(ais, count);
        else
            g_past16Costumes.reset();
    }
    void past16ToLoadLayout(int extra, const uint32_t *extraCostumes)
    {
        if (g_past16.armed)
            g_past16Costumes.enterLoadLayout(extra, extraCostumes);
    }
    void past16ToPlayLayout()
    {
        if (g_past16.armed)
            g_past16Costumes.leaveLoadLayout();
    }
    // AI `ai`'s play-layout costume (the match setup's), 0 outside a past-16 fight
    uint32_t past16PlayCostume(int ai) { return g_past16.armed ? g_past16Costumes.playAt(ai) : 0u; }

    // the match setup writes m_costume[13..16] into the four borrowed Shell words: their own values are kept first
    // (past-16 fights use Past16Costumes instead so Shell +0x2C14..+0x2C20 and SoundManager at +0x2C30 are never touched)
    void lendCostumeWords(uint8_t *rdram)
    {
        if (!g_on)
            return;
        g_fight.costumes.giveBack(rdram, wotm::sym::shellInfo);   // a fight whose load never reached InitPlayers
        g_fight.costumes = bf::CostumeLend{};
        if (!g_past16.armed)
            g_fight.costumes.lend(rdram, wotm::sym::shellInfo);
    }
    // after the match setup wrote them: the fight's costumes, lent again around every later InitPlayers (a retry or rematch calls it in place)
    void keepCostumeWords(uint8_t *rdram)
    {
        if (g_on && !g_past16.armed)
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
        // a file that ended past the spill cap (under kExtraSlots and its downward-step window in 128 MB) or past the end of RAM
        // must not be registered. The read guard below and the unzip's (zipInflateCodes, wotm_overrides.cpp) stop such a load earlier.
        const uint32_t a = addr & 0x1FFFFFFFu, cap = bf::spillCap(PS2_RAM_SIZE);
        if (uint64_t(a) + size > cap)
        {
            if (cap < PS2_RAM_SIZE)
                std::fprintf(stderr, "[bigfight] ERROR: a file at 0x%07x (%u bytes) crosses the spill cap at 0x%07x; stopping\n", a, size, cap);
            else
                std::fprintf(stderr, "[bigfight] ERROR: a file at 0x%07x (%u bytes) runs past the end of RAM (%u MB); stopping\n",
                             a, size, PS2_RAM_SIZE >> 20);
            runtime->requestStop();
            return;
        }
        if (bf::FileTable::add(rdram, k, addr, size, PS2_RAM_SIZE))
            return;
        // a file the table can't hold would leave the loader's next address (and the drawing) without it: stop rather than play on
        if (bf::FileTable::count(rdram, k) + 1 >= int32_t(bf::kSlots))
            std::fprintf(stderr, "[bigfight] ERROR: fileStatus: a file past the 32nd (kind %u at 0x%07x); stopping\n", unsigned(k), addr);
        else if (addr >= wotm::guestmem::kLayoutTop)
            std::fprintf(stderr, "[bigfight] ERROR: a file at 0x%07x (%u bytes) ends past the spill cap at 0x%07x; stopping\n", addr, size, cap);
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

    // Unnamed .lit4 float constants in the retail ELF used by EnemyInfo::init and Monster::getLookAtTarget
    constexpr uint32_t kEnemyInfoInitDistLit = 0x6F7AA0u;   // 1e10f (0x501502F9)
    constexpr uint32_t kLookAtMaxDistLit = 0x6F7D18u;

    float guestCosf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, float angle)
    {
        const Fn f = rt->lookupFunction(wotm::fn::cosf);
        if (!f)
            return std::cos(angle);
        const R5900Context saved = *ctx;
        ctx->f[12] = angle;
        ctx->r[31] = _mm_set_epi64x(0, 0);
        ctx->pc = wotm::fn::cosf;
        f(rdram, ctx, rt);
        wotmFinishGuestCall(rdram, ctx, rt);
        const float out = ctx->f[0];
        *ctx = saved;
        return out;
    }

    // ---- Widened EnemyInfo [30][29] behind its 9 users (runs only while g_wotmSlotsPast16 is set) ----
    void computeMonsterFovBox(const uint8_t *rdram, uint32_t monster, float center[4], float half[4])
    {
        const uint32_t cs = FAST_READ32(monster + 0xCu) & bf::kRamMask;
        auto rdf = [&](uint32_t a) { return bf::EnemyInfoWide::rdf(rdram, a); };
        for (int k = 0; k < 3; ++k)
            center[k] = rdf(cs + 0x10u + 4u * k) + rdf(cs + 0x40u + 4u * k) * 50.f;
        center[3] = 0.f;
        for (int k = 0; k < 3; ++k)
            half[k] = rdf(cs + 0x20u + 4u * k) * 30.f + rdf(cs + 0x30u + 4u * k) * 30.f + rdf(cs + 0x40u + 4u * k) * 50.f;
        half[3] = 0.f;
    }

    void enemyInfoUpdateWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t game = wotm::sym::shellGame;
        const uint32_t n = std::min<uint32_t>(FAST_READ32(game + 0x1203D4u), bf::kMaxSlots);
        const uint32_t unified = FAST_READ32(wotm::sym::gUseUnifiedView);
        const uint32_t sp = (GPR_U32(ctx, 29) & bf::kRamMask) - 0x180u;   // scratch inside current guest stack frame (0x00..0x1F ABI arg area)
        const uint32_t pBoxC = sp + 0x20u, pBoxH = sp + 0x30u, pLosA = sp + 0x40u, pLosB = sp + 0x50u, pHdRes = sp + 0x60u;
        const uint32_t callSp = sp;

        float boxC[bf::kMaxSlots][4] = {}, boxH[bf::kMaxSlots][4] = {};
        uint32_t pnum[bf::kMaxSlots] = {};
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t m = bf::slotAddr(game, i);
            pnum[i] = FAST_READ32(m + 0x18u);
            if (pnum[i] != 0u)
                computeMonsterFovBox(rdram, m, boxC[i], boxH[i]);
        }
        for (uint32_t i = 0; i < n; ++i)
        {
            if (pnum[i] == 0u)
                continue;
            const uint32_t mI = bf::slotAddr(game, i);
            for (uint32_t j = i + 1u; j < n; ++j)
            {
                if (pnum[j] == 0u)
                    continue;
                const uint32_t mJ = bf::slotAddr(game, j);
                bf::EnemyInfoWide::updatePairMath(rdram, i, j, mI, mJ);
                const uint32_t infoIJ = bf::EnemyInfoWide::infoAddr(i, j), infoJI = bf::EnemyInfoWide::infoAddr(j, i);
                if (pnum[i] != 1u)
                    wotm::guestmem::put<uint32_t>(rdram, infoIJ + 0x24u, 1u);
                else
                {
                    wotm::guestmem::copy(rdram, pBoxC, boxC[j], 16u);
                    wotm::guestmem::copy(rdram, pBoxH, boxH[j], 16u);
                    const uint32_t view = unified ? 0u : FAST_READ32(mI + 0x6CD8u);
                    const uint32_t inFov = wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::viewInFOV__FiP8_fvectorT1, {view, pBoxC, pBoxH}, callSp);
                    wotm::guestmem::put<uint32_t>(rdram, infoIJ + 0x24u, inFov);
                }
                if (pnum[j] != 1u)
                    wotm::guestmem::put<uint32_t>(rdram, infoJI + 0x24u, 1u);
                else
                {
                    wotm::guestmem::copy(rdram, pBoxC, boxC[i], 16u);
                    wotm::guestmem::copy(rdram, pBoxH, boxH[i], 16u);
                    const uint32_t view = unified ? 0u : FAST_READ32(mJ + 0x6CD8u);
                    const uint32_t inFov = wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::viewInFOV__FiP8_fvectorT1, {view, pBoxC, pBoxH}, callSp);
                    wotm::guestmem::put<uint32_t>(rdram, infoJI + 0x24u, inFov);
                }
            }
        }
        // Round-robin LOS test: one unordered pair per update (losTestA_2427, losTestB_2428)
        uint32_t losI = FAST_READ32(wotm::sym::losTestA_2427), losJ = FAST_READ32(wotm::sym::losTestB_2428);
        if (losI < n && losJ < n && losI != losJ && pnum[losI] != 0u && pnum[losJ] != 0u)
        {
            const uint32_t mA = bf::slotAddr(game, losI), mB = bf::slotAddr(game, losJ);
            const uint32_t infoAB = bf::EnemyInfoWide::infoAddr(losI, losJ), infoBA = bf::EnemyInfoWide::infoAddr(losJ, losI);
            wotm::guestmem::copy(rdram, pLosA, rdram + mA + 0x3E30u, 16u);
            wotm::guestmem::copy(rdram, pLosB, rdram + mB + 0x3E30u, 16u);
            bf::EnemyInfoWide::wrf(rdram, pLosA + 8u, bf::EnemyInfoWide::rdf(rdram, pLosA + 8u) + 45.f);
            bf::EnemyInfoWide::wrf(rdram, pLosB + 8u, bf::EnemyInfoWide::rdf(rdram, pLosB + 8u) + 45.f);
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::hdIgnore__FP3_cs, {FAST_READ32(mA + 0xCu)}, callSp);
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::hdIgnore__FP3_cs, {FAST_READ32(mB + 0xCu)}, callSp);
            const uint32_t los = wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::hdLosCSTest__FP8_fvectorT0P9_hdResulti,
                                                      {pLosA, pLosB, pHdRes, 0u}, callSp) != 0u
                                     ? 1u
                                     : 0u;
            wotm::guestmem::put<uint32_t>(rdram, infoBA + 0x20u, los);
            wotm::guestmem::put<uint32_t>(rdram, infoAB + 0x20u, los);
            wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::hdClearIgnore__Fv, {}, callSp);
        }
        if (n > 1u)
        {
            bf::EnemyInfoWide::advanceLosPair(n, losI, losJ);
            wotm::guestmem::put<uint32_t>(rdram, wotm::sym::losTestA_2427, losI);
            wotm::guestmem::put<uint32_t>(rdram, wotm::sym::losTestB_2428, losJ);
        }
        ret(ctx, 1);
    }

    uint32_t closestMonsterToPunchWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t game = wotm::sym::shellGame;
        const uint32_t self = GPR_U32(ctx, 4) & bf::kRamMask;
        const float maxDist = ctx->f[12], angle = ctx->f[13], reach = ctx->f[14];
        if (FAST_READ32(wotm::sym::assBossActive) != 0u)
        {
            const uint32_t boss = FAST_READ32(wotm::sym::assBoss) & bf::kRamMask;
            if (boss)
            {
                const uint32_t csSelf = FAST_READ32(self + 0xCu) & bf::kRamMask;
                const uint32_t csBoss = FAST_READ32(boss + 0xCu) & bf::kRamMask;
                if (bf::EnemyInfoWide::rdf(rdram, csSelf + 0x18u) - bf::EnemyInfoWide::rdf(rdram, csBoss + 0x18u) > 100.f)
                    return 0u;
            }
        }
        if (FAST_READ8(self + 0x6C50u) != 0u)
        {
            const uint32_t idx = FAST_READ32(self + 0x6C54u) & 0x7FFu;
            if (idx != 0u)
            {
                const uint32_t inter = wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::getInteractive__12Interactivesi, {idx});
                if (inter && FAST_READ32(inter & bf::kRamMask) == 1u && FAST_READ8((inter & bf::kRamMask) + 0xE8u) == 0u)
                {
                    const uint32_t cs = FAST_READ32(self + 0xCu) & bf::kRamMask;
                    const float dx = bf::EnemyInfoWide::rdf(rdram, cs + 0x10u) - bf::EnemyInfoWide::rdf(rdram, self + 0x6C60u);
                    const float dy = bf::EnemyInfoWide::rdf(rdram, cs + 0x14u) - bf::EnemyInfoWide::rdf(rdram, self + 0x6C64u);
                    const float dz = bf::EnemyInfoWide::rdf(rdram, cs + 0x18u) - bf::EnemyInfoWide::rdf(rdram, self + 0x6C68u);
                    if (dx * dx + dy * dy + dz * dz < reach * reach)
                        return inter;
                }
            }
        }
        const float c = guestCosf(rdram, ctx, runtime, angle * 0.5f);
        const bool skipAi = FAST_READ32(self + 0x18u) == 2u && FAST_READ32(wotm::sym::x_2Ai_s_attackOtherAi) == 0u;
        const bool unified = FAST_READ32(wotm::sym::gUseUnifiedView) != 0u;
        return bf::EnemyInfoWide::closestToPunchSearch(rdram, game, self, c, maxDist, reach, skipAi, unified);
    }

    template <int K>
    void enemyInfoUser(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16)
        {
            const uint32_t game = wotm::sym::shellGame;
            const uint32_t self = GPR_U32(ctx, 4) & bf::kRamMask;
            if constexpr (K == 0)   // EnemyInfo::update
                return enemyInfoUpdateWide(rdram, ctx, runtime);
            else if constexpr (K == 1)   // EnemyInfo::init
            {
                bf::EnemyInfoWide::initTable(rdram, FAST_READ32(kEnemyInfoInitDistLit));
                wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::add__11TaskManagerPFv_Uii,
                                     {wotm::sym::x_11TaskManager_global, wotm::fn::update__9EnemyInfo, 1u});
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 2)   // EnemyInfo::getInfo
            {
                const uint32_t i = FAST_READ32(self + 0x28u);
                const uint32_t j = FAST_READ32((GPR_U32(ctx, 5) & bf::kRamMask) + 0x28u);
                SET_GPR_U32(ctx, 2, bf::EnemyInfoWide::infoAddr(i, j));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 3)   // Monster::getClosestMonster(float)
            {
                SET_GPR_U32(ctx, 2, bf::EnemyInfoWide::closestMonster(rdram, game, self, ctx->f[12], bf::EnemyInfoWide::kDist3D));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 4)   // Monster::getClosestMonster2D(float)
            {
                SET_GPR_U32(ctx, 2, bf::EnemyInfoWide::closestMonster(rdram, game, self, ctx->f[12], bf::EnemyInfoWide::kDist2D));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 5)   // Monster::getClosestMonsterWithLos(float)
            {
                SET_GPR_U32(ctx, 2, bf::EnemyInfoWide::closestMonster(rdram, game, self, ctx->f[12], bf::EnemyInfoWide::kWithLos));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 6)   // Monster::getClosestMonsterToOrientation(float, float)
            {
                const float c = guestCosf(rdram, ctx, runtime, ctx->f[12]);
                SET_GPR_U32(ctx, 2, bf::EnemyInfoWide::closestToOrientation(rdram, game, self, c, ctx->f[13]));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 7)   // Monster::getClosestMonsterToPunch(float, float, float)
            {
                SET_GPR_U32(ctx, 2, closestMonsterToPunchWide(rdram, ctx, runtime));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            else if constexpr (K == 8)   // Monster::getLookAtTarget()
            {
                if (const uint32_t sticky = FAST_READ32(self + 0x6C00u))
                {
                    SET_GPR_U32(ctx, 2, sticky);
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
                const float c = guestCosf(rdram, ctx, runtime, 1.3089969f);
                const float bestDist = bf::EnemyInfoWide::rdf(rdram, kLookAtMaxDistLit);
                SET_GPR_U32(ctx, 2, bf::EnemyInfoWide::lookAtTargetSearch(rdram, game, self, c, bestDist));
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
        }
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
        if (g_on && !g_past16.armed)   // still lent from the match setup on the first; lent again on a retry or rematch
            g_fight.costumes.lendAgain(rdram, wotm::sym::shellInfo);
        g_origInitPlayers(rdram, ctx, runtime);
        if (!g_past16.armed)
            g_fight.costumes.giveBack(rdram, wotm::sym::shellInfo);
    }

    // ---- Past-16 AI costumes (up to 29 AI-path entries): supply the real costume at all 5 AI read sites without touching
    // Shell::m_mode (+0x2C10), +0x2C14..+0x2C20, or SoundManager (+0x2C30).
    // LoadMonstersDB (0x1A9FBC), LoadTexture (0x1A9A04), LoadResTexture (0x1A95DC): $s3 is 0-based AI index, $a3 is costume.
    // LoadMonstersDB sprintf (0x1AA010): $s3 is 0-based AI index, $a3 is costume.
    // InitPlayers -> TheGame::SetAIMonster: $a1 is 0-based AI index, $t0 is costume (installed outside wotmSkins::setAI).
    Fn g_origFormatFilename1 = nullptr, g_origSprintf = nullptr, g_origSetAIMonster = nullptr;

    void formatFilename1Costume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_past16.armed && g_past16Costumes.active && ctx->pc == wotm::fn::formatFilename1__5ShellPcPCciT2Q25Shell11_shFileType)
        {
            const uint32_t ra = GPR_U32(ctx, 31);
            if (ra == 0x1A9FBCu || ra == 0x1A9A04u || ra == 0x1A95DCu)
            {
                const int ai = static_cast<int>(GPR_U32(ctx, 19));   // $s3
                SET_GPR_S32(ctx, 7, static_cast<int32_t>(g_past16Costumes.loadAt(ai)));
            }
        }
        g_origFormatFilename1(rdram, ctx, runtime);
    }

    void sprintfCostume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_past16.armed && g_past16Costumes.active && ctx->pc == wotm::fn::sprintf && GPR_U32(ctx, 31) == 0x1AA010u)
        {
            const int ai = static_cast<int>(GPR_U32(ctx, 19));   // $s3
            SET_GPR_S32(ctx, 7, static_cast<int32_t>(g_past16Costumes.loadAt(ai)));
        }
        g_origSprintf(rdram, ctx, runtime);
    }

    void setAIMonsterCostume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_past16.armed && g_past16Costumes.active && ctx->pc == wotm::fn::SetAIMonster__7TheGameiiii)
        {
            const int ai = static_cast<int>(GPR_U32(ctx, 5));   // $a1
            SET_GPR_S32(ctx, 8, static_cast<int32_t>(g_past16Costumes.playAt(ai)));
        }
        g_origSetAIMonster(rdram, ctx, runtime);
    }

    // ---- initProgressBar(n, ...) in a past-16 fight: built for at most 10 files so its phase arrays never reach the collision grid's
    // node pool (bf::progressBarFiles) ----
    Fn g_origInitProgressBar = nullptr;
    void initProgressBarClamped(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const int32_t a0 = static_cast<int32_t>(GPR_U32(ctx, 4));
        const int32_t n = bf::progressBarArg(ctx->pc, wotm::fn::initProgressBar__Fiii, g_past16.armed, a0);
        if (n != a0)
            SET_GPR_S32(ctx, 4, n);
        g_origInitProgressBar(rdram, ctx, runtime);
    }

    // ---- Hard slot cap on TheGame::AddMonster: never form or write a slot past kMaxSlots (30) ----
    Fn g_origAddMonster = nullptr;

    void addMonsterGuarded(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::AddMonster__7TheGameP3_csii)
        {
            const uint32_t game = GPR_U32(ctx, 4) & bf::kRamMask;
            const uint32_t n = FAST_READ32(game + 0x1203D4u);
            if (!bf::canAddMonster(n, true))
            {
                std::fprintf(stderr, "[bigfight] ERROR: AddMonster called at slot %u (table cap %u); stopping\n", n, bf::kMaxSlots);
                runtime->requestStop();
                ret(ctx, -1);
                return;
            }
        }
        g_origAddMonster(rdram, ctx, runtime);
    }

    // ---- Widened LevelPickups::s_highlightPickup[16..29] (kExtraHighlights at 0x7FEA320): keeps slots 16..29 off s_activeList ----
    Fn g_origPickupsInit = nullptr, g_origPickupsPrune = nullptr, g_origPickupsKill = nullptr, g_origComputeHighlight = nullptr,
       g_origPickUpFeasible = nullptr, g_origPickUpInto = nullptr, g_origPickUpUpdate = nullptr, g_origSeekPickUpUpdate = nullptr,
       g_origSeekPickUpExit = nullptr;

    void pickupsInitWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::init__12LevelPickups)
            bf::ExtraHighlights::clear(rdram);
        g_origPickupsInit(rdram, ctx, runtime);
    }

    void pickupsPruneWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::prunePickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iterator)
            bf::ExtraHighlights::clearMatching(rdram, GPR_U32(ctx, 4));
        g_origPickupsPrune(rdram, ctx, runtime);
    }

    void pickupsKillWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::killPickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iteratori)
        {
            const uint32_t n = GPR_U32(ctx, 4), nm = n & bf::kRamMask;
            const uint32_t pk = nm ? (FAST_READ32(nm) & bf::kRamMask) : 0u;
            if (pk && FAST_READ32(pk + 0xCu) != 0u)
                bf::ExtraHighlights::clearMatching(rdram, n);
        }
        g_origPickupsKill(rdram, ctx, runtime);
    }

    void computeHighlightWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::computeHighlight__12LevelPickupsR7Monster)
        {
            const uint32_t m = GPR_U32(ctx, 4) & bf::kRamMask;
            const uint32_t idx = m ? FAST_READ32(m + 0x28u) : 0u;
            if (idx >= bf::kRetailSlots)
            {
                const uint32_t h = bf::ExtraHighlights::get(rdram, idx) & bf::kRamMask;
                if (h)
                {
                    const uint32_t pk = FAST_READ32(h) & bf::kRamMask;
                    const uint32_t cs = pk ? (FAST_READ32(pk + 0xCu) & bf::kRamMask) : 0u;
                    if (cs)
                    {
                        constexpr uint32_t kOne = 0x3F800000u;
                        wotm::guestmem::put<uint32_t>(rdram, cs + 0x70u, kOne);
                        wotm::guestmem::put<uint32_t>(rdram, cs + 0x74u, kOne);
                        wotm::guestmem::put<uint32_t>(rdram, cs + 0x78u, kOne);
                    }
                }
                const uint32_t sp = (GPR_U32(ctx, 29) & bf::kRamMask) - 0x60u;
                const uint32_t pA = sp + 0x20u, pB = sp + 0x30u;
                wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::getAttachRegion__11StatePickUpR8_fvectorT1, {m + 0xDC70u, pA, pB}, sp);
                const uint32_t next = wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::getClosestPickup__12LevelPickupsR8_fvectorT1, {pA, pB}, sp);
                bf::ExtraHighlights::set(rdram, idx, next);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
        }
        g_origComputeHighlight(rdram, ctx, runtime);
    }

    template <uint32_t Entry, Fn *Orig>
    void statePickUpBorrow(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == Entry)
        {
            const uint32_t st = GPR_U32(ctx, 4) & bf::kRamMask;
            const uint32_t m = st ? FAST_READ32(st + 0xCu) : 0u;
            const bf::HighlightBorrow borrow(rdram, m, false);
            (*Orig)(rdram, ctx, runtime);
            return;
        }
        (*Orig)(rdram, ctx, runtime);
    }

    void seekPickUpUpdateWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::updateAction__12AiSeekPickupR2Ai)
        {
            const uint32_t ai = GPR_U32(ctx, 5) & bf::kRamMask;
            const uint32_t m = ai ? FAST_READ32(ai) : 0u;
            const bf::HighlightBorrow borrow(rdram, m, false);
            g_origSeekPickUpUpdate(rdram, ctx, runtime);
            return;
        }
        g_origSeekPickUpUpdate(rdram, ctx, runtime);
    }

    void seekPickUpExitWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_wotmSlotsPast16 && ctx->pc == wotm::fn::getExitRelevance__12AiSeekPickupR2Ai)
        {
            const uint32_t ai = GPR_U32(ctx, 5) & bf::kRamMask;
            const uint32_t m = ai ? (FAST_READ32(ai) & bf::kRamMask) : 0u;
            const uint32_t idx = m ? FAST_READ32(m + 0x28u) : 0u;
            if (idx >= bf::kRetailSlots)
            {
                const uint32_t self = GPR_U32(ctx, 4) & bf::kRamMask;
                const float entryRel = bf::EnemyInfoWide::rdf(rdram, self + 0x34u);
                const float keep = entryRel > 1.0f ? entryRel : 1.0f;
                float out = keep;
                if (static_cast<int32_t>(FAST_READ32(self + 0x68u)) <= 0)
                {
                    const uint32_t navMode = FAST_READ32(ai + 0x9Cu);
                    const uint32_t pk = FAST_READ32(self + 0x60u) & bf::kRamMask;
                    if (navMode == 2u || !pk || FAST_READ32(pk + 0xCu) == 0u || FAST_READ32(pk + 0xD8u) != 0u)
                        out = 0.0f;
                    else
                    {
                        const int32_t counter = static_cast<int32_t>(FAST_READ32(self + 0x64u));
                        const uint32_t st = FAST_READ32(m + 0x34u) & bf::kRamMask;
                        if (counter > 0 && (!st || FAST_READ32(st) != 5u))
                            out = 0.0f;
                        else if (navMode == 1u && bf::ExtraHighlights::get(rdram, idx) == 0u)
                            out = 0.0f;
                        else
                        {
                            const uint32_t game = FAST_READ32(wotm::sym::game) & bf::kRamMask;
                            if (game && FAST_READ32(game + 0x1203D0u) == 7u)
                            {
                                const float losDist = bf::EnemyInfoWide::rdf(rdram, 0x6F79F8u);
                                if (bf::EnemyInfoWide::closestMonster(rdram, game, m, losDist, bf::EnemyInfoWide::kWithLos) == 0u)
                                    out = 0.0f;
                            }
                        }
                    }
                }
                ctx->f[0] = out;
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
        }
        g_origSeekPickUpExit(rdram, ctx, runtime);
    }

    // ---- sceCdRead(lsn, sectors, buf, mode): every disc file the game loads goes through it. In a big fight a read onto the tables'
    // page (the fight's file table and 16th row would be gone) or past the end of RAM (the address would wrap) is refused before its
    // bytes land and the runtime stops. The read reports success, so the game's read loops (fileReadf retries a failed read forever)
    // return to where the stop takes effect.
    Fn g_origCdRead = nullptr;

    void cdRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t sectors = GPR_U32(ctx, 5), buf = GPR_U32(ctx, 6);
        const uint32_t a = buf & 0x1FFFFFFFu, cap = bf::spillCap(PS2_RAM_SIZE);
        const bool tables = g_on && bf::readReachesTables(buf, sectors);
        const bool past = (g_on || a >= wotm::guestmem::kLayoutTop) && bf::readPastSpillCap(buf, sectors, PS2_RAM_SIZE) &&
                          !(g_memPool && bf::readInMemPool(buf, sectors));
        if (!tables && !past)
        {
            g_origCdRead(rdram, ctx, runtime);
            return;
        }
        if (tables)
            std::fprintf(stderr, "[bigfight] ERROR: a disc read of %u sectors into 0x%07x would overwrite the big-fight tables at 0x%07x; "
                                 "stopping\n", sectors, buf & bf::kRamMask, bf::kBase);
        else if (cap < PS2_RAM_SIZE && !bf::readPastRam(buf, sectors, PS2_RAM_SIZE))
            std::fprintf(stderr, "[bigfight] ERROR: a disc read of %u sectors into 0x%07x crosses the spill cap at 0x%07x; stopping\n",
                         sectors, a, cap);
        else   // the address would wrap to the bottom of RAM
            std::fprintf(stderr, "[bigfight] ERROR: a disc read of %u sectors into 0x%07x runs past the end of RAM (%u MB); stopping\n",
                         sectors, a, PS2_RAM_SIZE >> 20);
        runtime->requestStop();
        ret(ctx, 1);
    }

    // ---- Ai::updateOpponentList: in past-16 fights, keep at most the 15 nearest opponents so m_opponents[16] never spills onto Ai::pad (+0x44) ----
    Fn g_origUpdateOpponentList = nullptr;

    void aiUpdateOpponentList(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_wotmSlotsPast16 || ctx->pc != wotm::fn::updateOpponentList__2Ai)
            return g_origUpdateOpponentList(rdram, ctx, runtime);
        const uint32_t ai = GPR_U32(ctx, 4) & bf::kRamMask;
        const uint32_t game = wotm::sym::shellGame;
        const bool tub = FAST_READ32(game + 0x1203D0u) == 6u &&
                         wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::threeMileIsTubActive__Fv, {}) != 0u;
        const uint32_t n = std::min<uint32_t>(FAST_READ32(game + 0x1203D4u), bf::kMaxSlots);
        const uint32_t self = FAST_READ32(ai);
        const uint32_t selfTarget = self ? FAST_READ32((self & bf::kRamMask) + 0x68B4u) : 0u;
        const uint32_t selfCs = self ? (FAST_READ32((self & bf::kRamMask) + 0xCu) & bf::kRamMask) : 0u;
        const float sx = selfCs ? bf::EnemyInfoWide::rdf(rdram, selfCs + 0x10u) : 0.f;
        const float sy = selfCs ? bf::EnemyInfoWide::rdf(rdram, selfCs + 0x14u) : 0.f;
        const float sz = selfCs ? bf::EnemyInfoWide::rdf(rdram, selfCs + 0x18u) : 0.f;
        const uint32_t attackOtherAi = FAST_READ32(wotm::sym::x_2Ai_s_attackOtherAi);
        const float minZ = bf::EnemyInfoWide::rdf(rdram, wotm::sym::x_2Ai_s_ignoreZ);

        uint32_t cands[bf::kMaxSlots] = {};
        float distSq[bf::kMaxSlots] = {};
        size_t count = 0;
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t m = bf::slotAddr(game, i);
            const uint32_t pnum = FAST_READ32(m + 0x18u);
            if (pnum == 0u || (pnum == 2u && attackOtherAi == 0u))
                continue;
            const uint32_t cs = FAST_READ32(m + 0xCu) & bf::kRamMask;
            if (!cs || bf::EnemyInfoWide::rdf(rdram, cs + 0x18u) < minZ)
                continue;
            if (FAST_READ8(m + 0xE8u) != 0u || m == self || m == selfTarget)
                continue;
            if (tub && wotm_save::guestCall(rdram, ctx, runtime, wotm::fn::inTub__2AiR8_fvector, {ai, cs + 0x10u}) != 0u)
                continue;
            const float dx = bf::EnemyInfoWide::rdf(rdram, cs + 0x10u) - sx;
            const float dy = bf::EnemyInfoWide::rdf(rdram, cs + 0x14u) - sy;
            const float dz = bf::EnemyInfoWide::rdf(rdram, cs + 0x18u) - sz;
            cands[count] = m;
            distSq[count] = dx * dx + dy * dy + dz * dz;
            ++count;
        }
        uint32_t out[16] = {};
        bf::selectNearestOpponents(cands, distSq, count, out);
        wotm::guestmem::copy(rdram, ai + 4u, out, sizeof out);
        ctx->pc = GPR_U32(ctx, 31);
    }

    // ---- D8 step 3: native table at 30 (kExtraSlots, kExtraMonsters, kExtraInteractives) ----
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
                bf::ExtraHighlights::clear(rdram);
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
        if ((g_origUpdateOpponentList = runtime.lookupFunction(wotm::fn::updateOpponentList__2Ai)))
            runtime.registerFunction(wotm::fn::updateOpponentList__2Ai, &aiUpdateOpponentList);
        if ((g_origFormatFilename1 = runtime.lookupFunction(wotm::fn::formatFilename1__5ShellPcPCciT2Q25Shell11_shFileType)))
            runtime.registerFunction(wotm::fn::formatFilename1__5ShellPcPCciT2Q25Shell11_shFileType, &formatFilename1Costume);
        if ((g_origSprintf = runtime.lookupFunction(wotm::fn::sprintf)))
            runtime.registerFunction(wotm::fn::sprintf, &sprintfCostume);
        if ((g_origSetAIMonster = runtime.lookupFunction(wotm::fn::SetAIMonster__7TheGameiiii)))
            runtime.registerFunction(wotm::fn::SetAIMonster__7TheGameiiii, &setAIMonsterCostume);
        if ((g_origInitProgressBar = runtime.lookupFunction(wotm::fn::initProgressBar__Fiii)))
            runtime.registerFunction(wotm::fn::initProgressBar__Fiii, &initProgressBarClamped);
        if ((g_origAddMonster = runtime.lookupFunction(wotm::fn::AddMonster__7TheGameP3_csii)))
            runtime.registerFunction(wotm::fn::AddMonster__7TheGameP3_csii, &addMonsterGuarded);
        if ((g_origPickupsInit = runtime.lookupFunction(wotm::fn::init__12LevelPickups)))
            runtime.registerFunction(wotm::fn::init__12LevelPickups, &pickupsInitWide);
        if ((g_origPickupsPrune = runtime.lookupFunction(wotm::fn::prunePickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iterator)))
            runtime.registerFunction(wotm::fn::prunePickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iterator, &pickupsPruneWide);
        if ((g_origPickupsKill = runtime.lookupFunction(wotm::fn::killPickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iteratori)))
            runtime.registerFunction(wotm::fn::killPickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iteratori, &pickupsKillWide);
        if ((g_origComputeHighlight = runtime.lookupFunction(wotm::fn::computeHighlight__12LevelPickupsR7Monster)))
            runtime.registerFunction(wotm::fn::computeHighlight__12LevelPickupsR7Monster, &computeHighlightWide);
        if ((g_origPickUpFeasible = runtime.lookupFunction(wotm::fn::transitionFeasible__11StatePickUp)))
            runtime.registerFunction(wotm::fn::transitionFeasible__11StatePickUp,
                                     &statePickUpBorrow<wotm::fn::transitionFeasible__11StatePickUp, &g_origPickUpFeasible>);
        if ((g_origPickUpInto = runtime.lookupFunction(wotm::fn::transitionInto__11StatePickUp)))
            runtime.registerFunction(wotm::fn::transitionInto__11StatePickUp,
                                     &statePickUpBorrow<wotm::fn::transitionInto__11StatePickUp, &g_origPickUpInto>);
        if ((g_origPickUpUpdate = runtime.lookupFunction(wotm::fn::update__11StatePickUp)))
            runtime.registerFunction(wotm::fn::update__11StatePickUp,
                                     &statePickUpBorrow<wotm::fn::update__11StatePickUp, &g_origPickUpUpdate>);
        if ((g_origSeekPickUpUpdate = runtime.lookupFunction(wotm::fn::updateAction__12AiSeekPickupR2Ai)))
            runtime.registerFunction(wotm::fn::updateAction__12AiSeekPickupR2Ai, &seekPickUpUpdateWide);
        if ((g_origSeekPickUpExit = runtime.lookupFunction(wotm::fn::getExitRelevance__12AiSeekPickupR2Ai)))
            runtime.registerFunction(wotm::fn::getExitRelevance__12AiSeekPickupR2Ai, &seekPickUpExitWide);
    }
}
