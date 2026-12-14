// AI (wotm_overrides.cpp includes it): log of the actions (WOTM_AILOG=1) and the player's opponents under the AI in adventure (WOTM_AIVSAI, below).
//   - "[ai] <field> m<slot> <Class>": an action (AiActionTuple) that starts, with the class taken from the vtable (m_name is empty in all of them).
//   - "... <Class> lasted N fields": an action that ends after more than 2 s.
//   - "... counter hit|missed": end of each AiCounterReflex, judged by the target's health at the start and at the end.
//   - "... opponents: m<slot>... gate N": every 10 s per AI, its list of opponents and the *m_gate (0 = any action starts).

#include "wotm_arcade.h"   // arcade fights 1 to 4 (m_mode 2 and 3) have the sides too (runAsSides)

namespace wotm_ai
{
using wotm_modes4::rd32;
using wotm_split4::rdF;
namespace fn = wotm::fn;

constexpr uint32_t kSlots = wotm_split4::kGame + 0xB80, kSlotStride = 0x11190, kHealth = 0x44C;
// AiActionTuple
constexpr uint32_t kLastEnter = 0x20, kVptr = 0x44;
// AiCounterReflex
constexpr uint32_t kTarget = 0x48;
// Field counter that timerGetFieldCount returns (a local variable in timer.c, unnamed in the ELF)
constexpr uint32_t kFieldCount = 0x006F8DBCu;

struct Hook
{
    uint32_t addr;
    PS2Runtime::RecompiledFunction orig;
};
Hook g_execute{fn::execute__13AiActionTupleR2Ai}, g_deactivate{fn::deactivate__13AiActionTupleR2Ai},
    g_counterEnter{fn::enterAction__15AiCounterReflexR2Ai}, g_counterExit{fn::exitAction__15AiCounterReflexR2Ai};

int field(uint8_t *rdram) { return static_cast<int32_t>(rd32(rdram, kFieldCount)); }

int slotOfMonsterPtr(uint32_t m)
{
    return wotm::bigfight::slotOfAddr(wotm_split4::kGame, m, wotm::bigfight::kMaxSlots24, wotm_bigfight::past16Active());
}

int slotOf(uint8_t *rdram, uint32_t ai)
{
    return slotOfMonsterPtr(rd32(rdram, ai));
}

const char *nameOf(uint8_t *rdram, uint32_t tuple)
{
    const wotm::symtab::Entry *e = wotm::symtab::find(rd32(rdram, tuple + kVptr));
    const char *name = e ? e->name : "?";
    if (std::strncmp(name, "_vt$", 4) == 0)   // _vt$<n><Class>
        for (name += 4; *name >= '0' && *name <= '9';)
            ++name;
    return name;
}

void executeHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc != g_execute.addr)
    {
        g_execute.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t tuple = GPR_U32(ctx, 4) & 0x1FFFFFFFu, ai = GPR_U32(ctx, 5) & 0x1FFFFFFFu;
    const bool idle = static_cast<int32_t>(rd32(rdram, tuple + kLastEnter)) < 0;
    g_execute.orig(rdram, ctx, runtime);
    if (idle && static_cast<int32_t>(rd32(rdram, tuple + kLastEnter)) >= 0)
        std::fprintf(stderr, "[ai] %d m%d %s\n", field(rdram), slotOf(rdram, ai), nameOf(rdram, tuple));
}

void deactivateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_deactivate.addr)
    {
        const uint32_t tuple = GPR_U32(ctx, 4) & 0x1FFFFFFFu, ai = GPR_U32(ctx, 5) & 0x1FFFFFFFu;
        const int32_t since = static_cast<int32_t>(rd32(rdram, tuple + kLastEnter));
        if (since >= 0 && field(rdram) - since > 120)
            std::fprintf(stderr, "[ai] %d m%d %s lasted %d fields\n", field(rdram), slotOf(rdram, ai), nameOf(rdram, tuple), field(rdram) - since);
    }
    g_deactivate.orig(rdram, ctx, runtime);
}

// Every 600 fields per AI: opponents (Ai::m_opponents, slots) and the gate (*m_gate; 0 = all actions may start)
Hook g_brain{fn::update__7AiBrainR2Ai};
void brainHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_brain.addr)
    {
        const uint32_t ai = GPR_U32(ctx, 5) & 0x1FFFFFFFu;
        const int s = slotOf(rdram, ai), now = field(rdram);
        static int s_last[wotm::bigfight::kMaxSlots24] = {};
        if (s >= 0 && s < int(wotm::bigfight::kMaxSlots24) && now - s_last[s] >= 600)
        {
            s_last[s] = now;
            char buf[96];
            int k = 0;
            for (uint32_t i = 0; i < 16; ++i)
            {
                const uint32_t o = rd32(rdram, ai + 4 + 4 * i) & 0x1FFFFFFFu;
                if (!o)
                    break;
                k += std::snprintf(buf + k, sizeof buf - k, " m%d", slotOfMonsterPtr(o));
                if (k >= int(sizeof buf) - 8)
                    break;
            }
            buf[k] = 0;
            const uint32_t gate = rd32(rdram, ai + 0x2E0) & 0x1FFFFFFFu;
            std::fprintf(stderr, "[ai] %d m%d opponents:%s gate %d\n", now, s, k ? buf : " none",
                         gate ? static_cast<int32_t>(rd32(rdram, gate)) : -1);
        }
    }
    g_brain.orig(rdram, ctx, runtime);
}

// WOTM_AIVSAI in adventure (mode 1). With Ai::s_attackOtherAi off (adventure), the AI only attacks monsters with m_playerNum 1 (the player):
// Ai::updateOpponentList and the actions (AiSeekMonster::getBestTarget and others) skip the ones with 2, and the punch of a monster with 2
// (PunchSwipeConfigBase::collisTestCloseRangeAttack) does not hit another one with 2. Under WOTM_AIVSAI the players also have 2: nobody
// had a target and, even with a target, a punch did no damage between a player and a stage AI (a thrown object did). During Ai::updateInputs (a
// monster's whole AI in a frame) and the punch test:
//   - for a player: s_attackOtherAi on (the stage AIs become targets); in the AI, the other players (allies) leave the opponent list;
//   - for a stage AI: the players have m_playerNum 1.
constexpr uint32_t kPlayerNum = 0x18, kNumPlayers = wotm_split4::kShell + 0x2BB4, kMode = wotm_split4::kShell + 0x2C10,
                   kMonsters = wotm_split4::kGame + 0x120380, kAttackOtherAi = wotm::sym::x_2Ai_s_attackOtherAi;
Hook g_updateInputs{fn::updateInputs__2Ai}, g_opponents{fn::updateOpponentList__2Ai},
    g_punch{fn::collisTestCloseRangeAttack__20PunchSwipeConfigBaseiP7MonsterR10HitHistoryi};
uint32_t g_allies[4] = {};
int g_numAllies = 0;   // > 0: inside a player's updateInputs
bool g_inSides = false;

// Calls the original with the adventure's sides as seen by the monster self (allies: fills g_allies when self is a player)
void runAsSides(Hook &h, uint32_t self, bool allies, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t n = std::min<uint32_t>(rd32(rdram, kNumPlayers), 4u);
    const uint32_t mode = rd32(rdram, kMode);
    // the same in arcade fights 1 to 4 (m_mode 2 and 3, with s_attackOtherAi off as in the adventure): without it the bot went for the other
    // players (m_playerNum 1) and could not hit the CPUs, and the CPUs did not see the bots
    const bool sides = mode == 1u || ((mode == 2u || mode == 3u) && wotm_arcade::g_on.load(std::memory_order_relaxed));
    if (ctx->pc != h.addr || !sides || !n || g_inSides)
    {
        h.orig(rdram, ctx, runtime);
        return;
    }
    uint32_t mon[4] = {}, num[4] = {};
    bool selfPlayer = false;
    for (uint32_t i = 0; i < n; ++i)
        selfPlayer |= (mon[i] = rd32(rdram, kMonsters + 4 * i) & 0x1FFFFFFFu) == self;
    g_inSides = true;
    if (selfPlayer)
    {
        const uint32_t saved = rd32(rdram, kAttackOtherAi);
        if (allies)
        {
            std::copy(mon, mon + 4, g_allies);
            g_numAllies = int(n);
        }
        FAST_WRITE32(kAttackOtherAi, 1u);
        h.orig(rdram, ctx, runtime);
        FAST_WRITE32(kAttackOtherAi, saved);
        g_numAllies = 0;
    }
    else
    {
        for (uint32_t i = 0; i < n; ++i)
            if (mon[i] >= kSlots && (num[i] = rd32(rdram, mon[i] + kPlayerNum)) == 2u)
                FAST_WRITE32(mon[i] + kPlayerNum, 1u);
        h.orig(rdram, ctx, runtime);
        for (uint32_t i = 0; i < n; ++i)
            if (num[i] == 2u)
                FAST_WRITE32(mon[i] + kPlayerNum, 2u);
    }
    g_inSides = false;
}

void updateInputsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    runAsSides(g_updateInputs, rd32(rdram, GPR_U32(ctx, 4) & 0x1FFFFFFFu) & 0x1FFFFFFFu, true, rdram, ctx, runtime);
}

void punchHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    runAsSides(g_punch, GPR_U32(ctx, 6) & 0x1FFFFFFFu, false, rdram, ctx, runtime);
}

// A player's opponent list (inside updateInputsHook): without the allies
void opponentsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t a0 = GPR_U32(ctx, 4), ai = a0 & 0x1FFFFFFFu, ra = GPR_U32(ctx, 31);
    const bool on = ctx->pc == g_opponents.addr && g_numAllies > 0;
    g_opponents.orig(rdram, ctx, runtime);
    if (!on || ctx->pc != ra)
        return;
    uint32_t k = 0;
    for (uint32_t i = 0; i < 16; ++i)
    {
        const uint32_t o = rd32(rdram, ai + 4 + 4 * i);
        if (!o)
            break;
        if (std::find(g_allies, g_allies + g_numAllies, o & 0x1FFFFFFFu) == g_allies + g_numAllies)
            FAST_WRITE32(ai + 4 + 4 * k++, o);
    }
    FAST_WRITE32(ai + 4 + 4 * k, 0u);
    ctx->r[2] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0 + 4 + 4 * k)));   // end of the list
}

// Target and its health at the start of each counter, per tuple (each Ai has its own)
struct Counter
{
    uint32_t tuple = 0, target = 0;
    float health = 0.f;
};
Counter g_counters[16];
Counter &counterOf(uint32_t tuple)
{
    for (Counter &c : g_counters)
        if (c.tuple == tuple || !c.tuple)
        {
            c.tuple = tuple;
            return c;
        }
    static int s_next = 0;
    Counter &c = g_counters[s_next++ & 15];
    c = Counter{tuple};
    return c;
}

void counterEnterHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_counterEnter.addr)
    {
        Counter &c = counterOf(GPR_U32(ctx, 4) & 0x1FFFFFFFu);
        c.target = rd32(rdram, c.tuple + kTarget) & 0x1FFFFFFFu;
        c.health = c.target >= kSlots ? rdF(rdram, c.target + kHealth) : 0.f;
    }
    g_counterEnter.orig(rdram, ctx, runtime);
}

void counterExitHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_counterExit.addr)
    {
        const Counter &c = counterOf(GPR_U32(ctx, 4) & 0x1FFFFFFFu);
        const bool hit = c.target >= kSlots && rdF(rdram, c.target + kHealth) < c.health;
        std::fprintf(stderr, "[ai] %d m%d counter %s\n", field(rdram), slotOf(rdram, GPR_U32(ctx, 5) & 0x1FFFFFFFu), hit ? "hit" : "missed");
    }
    g_counterExit.orig(rdram, ctx, runtime);
}

void install(PS2Runtime &runtime)
{
    if (const char *e = std::getenv("WOTM_AIVSAI"); e && *e && *e != '0')
    {
        if ((g_opponents.orig = runtime.lookupFunction(g_opponents.addr)) && (g_updateInputs.orig = runtime.lookupFunction(g_updateInputs.addr)))
        {
            runtime.registerFunction(g_opponents.addr, &opponentsHook);
            runtime.registerFunction(g_updateInputs.addr, &updateInputsHook);
        }
        if ((g_punch.orig = runtime.lookupFunction(g_punch.addr)))
            runtime.registerFunction(g_punch.addr, &punchHook);
    }
    if (const char *e = std::getenv("WOTM_AILOG"); !e || !*e || *e == '0')
        return;
    struct H { Hook *h; PS2Runtime::RecompiledFunction fn; };
    const H hooks[] = {
        {&g_execute, &executeHook}, {&g_deactivate, &deactivateHook}, {&g_brain, &brainHook}, {&g_counterEnter, &counterEnterHook}, {&g_counterExit, &counterExitHook},
    };
    for (const H &h : hooks)
        if (!(h.h->orig = runtime.lookupFunction(h.h->addr)))
        {
            std::fprintf(stderr, "[ai] off: function %x has no function in the runtime\n", h.h->addr);
            return;
        }
    for (const H &h : hooks)
        runtime.registerFunction(h.h->addr, h.fn);
    std::fprintf(stderr, "[ai] AI action log\n");
}
} // namespace wotm_ai
