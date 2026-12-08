// wotm_lms.inc: Last Monster Standing mode (NATIVO.md, "Last Monster Standing"), included by wotm_overrides.cpp after
// wotm_arcade.inc (the hooks here wrap the arcade's).
//  - Entered through the LAST MONSTER STANDING row of screens 2 and 5 (wotm_mainmenu.inc arms g_armed); the flow is the free-for-all's: m_mode 2
//    (1 player against CPUs) or 3 (2 to 4 players, with or without CPUs). The fight's InitPlayerLives turns the mode on.
//  - Everyone against everyone. Each monster (player or CPU) has X respawns (the LMS RESPAWNS option, 0 to 9): a player who is out with lives
//    left respawns in place (wotm_coop::revive), a CPU that is out with a respawn left comes back through aiInit; with none left, it leaves the scene (player: wotm_coop::eliminate,
//    the screen with whoever is left). The retail gameResolveLifeAndDeath (which ends the round at the first monster out) is replaced by the one here.
//  - End: one player is left (their victory pose, as in the arcade) or no player is left (ends at once; the CPU with the most
//    respawns left wins, then the one with the most health). The fight's Evaluate opens the free-for-all dialog 5 (PLAYER n WINS / AI WINS,
//    PLAY AGAIN, QUIT) with the winner in m_won[0]; PLAY AGAIN redoes the fight in the same session (InitPlayers and InitPlayerLives).
//  - The debug menu's "win the fight" zeroes the CPUs' respawns before knocking them down (cheatWin).
//  - WOTM_LMS=<respawns> turns the mode on in the first fight (test with WOTM_MATCH, no menu).
#include "wotm_lms.h"

namespace wotm_lms
{
using wotm_modes4::call;
using wotm_modes4::monster;
using wotm_modes4::rd32;
using wotm_modes4::rd8;
using wotm_modes4::wr32;
using wotm_split4::kGame;
using wotm_split4::kShell;
using wotm_split4::rdF;
namespace fn = wotm::fn;

constexpr uint32_t kMode = kShell + 0x2C10, kNumPlayers = kShell + 0x2BB4, kLives = kShell + 0x2BBC;
constexpr uint32_t kGameMode = kGame + 0x1203C8, kWon0 = kGame + 0x12043C;
// Monster
constexpr uint32_t kKiller = 0x846C;   // Monster::m_killer: the monster that brought this one down (a pointer, 0 = none)
constexpr uint32_t kCs = 0xC, kPlayerNum = 0x18, kMonsterNum = 0x28, kState = 0x34, kDead = 0xE8, kOut = 0xF6, kVictorious = 0xF7,
                   kHealth = 0x44C, kVictoryState = 0x10E70;
using wotm_coop::kNumSlots;
using wotm_coop::kSlots;
using wotm_coop::kSlotStride;
constexpr int kMaxSlots = wotm::fightbook::kMaxSlots, kWinTimeout = 300;   // victory frames without kVictorious before forcing the exit
static_assert(kMaxSlots == int(wotm::bigfight::kMaxSlots24), "LMS slot cap matches past-16 table");

// fight state (zeroed in each fight's InitPlayerLives, including on PLAY AGAIN)
int g_respawns = 0;
bool g_humOut[4] = {}, g_aiOut[kMaxSlots] = {};
int g_winFrames = 0;
bool g_ended = false, g_countLogged = false;
uint32_t g_winner = 0, g_lastOut = 0;
int g_envRespawns = -1;   // WOTM_LMS

struct Hook
{
    uint32_t addr;
    PS2Runtime::RecompiledFunction orig;
};
Hook g_lives{fn::InitPlayerLives__5Shell}, g_lifeDeath{fn::gameResolveLifeAndDeath__7TheGame},
    g_evalCh{fn::EvaluateOnePlayerChallengeStatus__5Shelli}, g_evalAi{fn::EvaluateMultiPlayerBattleStatusAI__5Shelli},
    g_evalNoAi{fn::EvaluateMultiPlayerBattleStatusNoAI__5Shelli}, g_userint{fn::userintMain__Fv}, g_viewCs{fn::viewGetViewCs__Fi};
uint32_t g_dialogCs = 0;   // the _cs that the end-of-fight dialog gets in viewGetViewCs (evalFight)
int g_dialogCsCalls = 0;

int players(uint8_t *rdram) { return std::clamp(static_cast<int32_t>(rd32(rdram, kNumPlayers)), 1, 4); }
int slotCount(uint8_t *rdram)
{
    const int cap = wotm_bigfight::past16Active() ? kMaxSlots : int(wotm::bigfight::kRetailSlots);
    return std::min(static_cast<int>(rd32(rdram, kNumSlots)), cap);
}
uint32_t slot(int s) { return wotm::bigfight::slotAddr(kGame, uint32_t(s)); }
// The slot index of monster `m` (a game address), -1 when it is not one of TheGame's monster slots
int slotOfMonster(uint8_t *rdram, uint32_t m)
{
    return wotm::bigfight::slotOfAddr(kGame, m, uint32_t(slotCount(rdram)), wotm_bigfight::past16Active());
}
// A monster went down: the book counts the death and credits the kill to the monster that did it
void recordDeath(uint8_t *rdram, int victimSlot, uint32_t m)
{
    g_book.recordDeath(victimSlot, slotOfMonster(rdram, rd32(rdram, m + kKiller)));
}
bool fightMode(uint8_t *rdram)
{
    const uint32_t gm = rd32(rdram, kGameMode);
    return gm == 2u || gm == 3u;
}

bool standing(uint8_t *rdram, uint32_t m)
{
    return m && !rd8(rdram, m + kOut) && !rd32(rdram, m + kDead) && rdF(rdram, m + kHealth) > 0.f;
}

void show(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m, bool on)
{
    call(rdram, ctx, runtime, fn::hierSetCsDrawMe__FP3_csUc, {rd32(rdram, m + kCs), on ? 1u : 0u});
    call(rdram, ctx, runtime, fn::setShadowOnOff__7Monsterb, {m, on ? 1u : 0u});
}

void leave(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t game)
{
    if (rd32(rdram, wotm::sym::gRtReturn))
        return;
    call(rdram, ctx, runtime, fn::rtReturnToShell__Fii, {0u, 0x1Eu});
    call(rdram, ctx, runtime, fn::fadeOut__7TheGamei, {game, 4u});
}

// One line with the book of the fight (slot: kills/deaths/respawns left), for the monsters that are in their slots
void logBook(uint8_t *rdram)
{
    std::fprintf(stderr, "[lms] book:");
    for (int s = 0, n = slotCount(rdram); s < n; ++s)
        std::fprintf(stderr, " %d:%d/%d/%d", s, g_book.kills(s), g_book.deaths(s), g_book.respawnsLeft(s));
    std::fprintf(stderr, "\n");
}

// The debug menu's "win the fight" (wotm_overrides.cpp): the CPUs that are knocked down stay out
void cheatWin()
{
    if (!on())
        return;
    for (int s = 0; s < g_book.slots(); ++s)
        g_book.clearRespawns(s);
    std::fprintf(stderr, "[lms] win the fight: CPUs without respawns\n");
}

// Shell::InitPlayerLives (leaf): X + 1 lives per player, X respawns per CPU
void livesHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const bool entry = ctx->pc == g_lives.addr;
    const uint32_t ra = GPR_U32(ctx, 31);
    g_lives.orig(rdram, ctx, runtime);
    if (!entry || ctx->pc != ra)
        return;
    const uint32_t mode = rd32(rdram, kMode);
    if (g_envRespawns >= 0 && !g_armed && !on() && (mode == 2u || mode == 3u))
    {
        g_armed = true;   // WOTM_LMS: the first fight
        std::fprintf(stderr, "[lms] armed by WOTM_LMS (%d respawn(s))\n", g_envRespawns);
    }
    if (!g_armed || (mode != 2u && mode != 3u))
        return;
    g_on = true;   // g_armed stays: PLAY AGAIN comes through here again
    g_respawns = g_envRespawns >= 0 ? g_envRespawns : wotm::settings::get(wotm::settings::LmsRespawns);
    const int n = players(rdram);
    for (int i = 0; i < 4; ++i)
        wr32(rdram, kLives + 4u * uint32_t(i), i < n ? uint32_t(g_respawns + 1) : 0u);
    // m_killTarget (the "first to" of free-for-all screen 15): with it > 0, retail's StateDeath::transitionInto, when the killer's wins
    // reach it, opens the FFA victory (gUseUnifiedView, camera 2 on the victim with POV 7) that LMS never ends; the camera
    // stayed stuck on the victim. Here the end is LMS's own.
    wr32(rdram, kShell + 0x2A44, 0u);
    // CPUs that went out in the previous fight (PLAY AGAIN): aiInit already gave back m_playerNum 2; the drawing and the shadow come back here
    for (int s = 0; s < kMaxSlots; ++s)
        if (g_aiOut[s] && s < slotCount(rdram))
            show(rdram, ctx, runtime, slot(s), true);
    std::fill(std::begin(g_humOut), std::end(g_humOut), false);
    std::fill(std::begin(g_aiOut), std::end(g_aiOut), false);
    g_book.reset(g_respawns, kMaxSlots);   // the monsters are not in their slots yet: kNumSlots is still 0 here
    g_winFrames = 0;
    g_ended = false;
    g_winner = g_lastOut = 0;
    g_countLogged = false;
    std::fprintf(stderr, "[lms] fight (m_mode %u): %d player(s), %d slot(s), %d respawn(s) each\n", mode, n, slotCount(rdram), g_respawns);
}

// Player p's victory pose (retail's mode 1 model; StateVictory::transitionOK in m_mode 2 and 3 asks for m_killTarget)
void tryPose(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t p)
{
    const uint32_t st = rd32(rdram, p + kState) & 0x1FFFFFFFu;
    if (st < 0x1000u || rd32(rdram, st) == 0x40u)
        return;
    const uint32_t gm = rd32(rdram, kGameMode);
    wr32(rdram, kGameMode, 1u);
    const bool ok = call(rdram, ctx, runtime, fn::transitionOK__12StateVictory, {p + kVictoryState}) != 0;
    wr32(rdram, kGameMode, gm);
    if (ok)
    {
        call(rdram, ctx, runtime, fn::enterNewState__7MonsterP12MonsterState, {p, p + kVictoryState});
        std::fprintf(stderr, "[lms] victory pose (frame %d)\n", g_winFrames);
    }
}

// TheGame::gameResolveLifeAndDeath (m_mode 2 and 3): whoever falls respawns while they have respawns left; the fight ends with a single one standing
void lifeDeathHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc != g_lifeDeath.addr || !on() || !fightMode(rdram))
    {
        g_lifeDeath.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t game = GPR_U32(ctx, 4);
    ctx->pc = GPR_U32(ctx, 31);
    if (rd32(rdram, wotm::sym::gRtReturn))
        return;
    const int n = players(rdram);
    if (g_ended)
    {   // the winner already left: the pose (player only) and the exit after kWinTimeout frames
        const bool posed = rd8(rdram, g_winner + kVictorious) != 0;
        if (++g_winFrames > kWinTimeout || posed)
        {
            std::fprintf(stderr, "[lms] end of the fight (%s, frame %d)\n", posed ? "pose" : "no pose", g_winFrames);
            leave(rdram, ctx, runtime, game);
            return;
        }
        if (wotm_modes4::playerOf(rdram, g_winner, n) >= 0 && standing(rdram, g_winner))
            tryPose(rdram, ctx, runtime, g_winner);
        return;
    }
    int humans = 0, outNow = 0, outList[4] = {};
    uint32_t lastHuman = 0;
    for (int i = 0; i < n; ++i)
    {
        const uint32_t m = monster(rdram, i);
        if (!m || g_humOut[i])
            continue;
        if (rd8(rdram, m + kOut))
        {
            const int lives = static_cast<int32_t>(rd32(rdram, kLives + 4u * uint32_t(i)));
            recordDeath(rdram, i, m);
            if (lives > 1)
            {
                g_book.spendRespawn(i);
                wotm_coop::revive(rdram, ctx, runtime, i, lives - 1);
            }
            else
            {
                g_humOut[i] = true;
                g_lastOut = m;
                outList[outNow++] = i;
                std::fprintf(stderr, "[lms] player %d is out of the fight\n", i + 1);
                continue;
            }
        }
        ++humans;
        lastHuman = m;
    }
    // The monster is hidden and the screen shows whoever is left; the last player to fall stays on their screen until the dialog (like coop's game over)
    for (int k = 0; k < outNow; ++k)
        if (humans)
            wotm_coop::eliminate(rdram, ctx, runtime, outList[k], n);
        else
            wr32(rdram, kLives + 4u * uint32_t(outList[k]), 0u);
    int cpus = 0;
    uint32_t best = 0;
    for (int s = 0, slots = slotCount(rdram); s < slots; ++s)
    {
        const uint32_t m = slot(s);
        if (g_aiOut[s] || wotm_modes4::playerOf(rdram, m, n) >= 0)
            continue;
        if (rd8(rdram, m + kOut))
        {
            recordDeath(rdram, s, m);
            if (g_book.spendRespawn(s))
            {
                call(rdram, ctx, runtime, fn::aiInit__7Monster, {m});
                std::fprintf(stderr, "[lms] CPU (slot %d) respawns (%d left)\n", s, g_book.respawnsLeft(s));
            }
            else
            {
                g_aiOut[s] = true;
                g_lastOut = m;
                show(rdram, ctx, runtime, m, false);
                wr32(rdram, m + kPlayerNum, 0u);   // like endurance: out of the target counts and the HUD
                std::fprintf(stderr, "[lms] CPU (slot %d) is out of the fight\n", s);
                continue;
            }
        }
        ++cpus;
        if (!best)
            best = m;
        else
        {
            const int sb = slotOfMonster(rdram, best);
            const float hm = rdF(rdram, m + kHealth), hb = rdF(rdram, best + kHealth);
            if (g_book.respawnsLeft(s) > g_book.respawnsLeft(sb) || (g_book.respawnsLeft(s) == g_book.respawnsLeft(sb) && hm > hb))
                best = m;
        }
    }
    if (!g_countLogged)
        std::fprintf(stderr, "[lms] in play: %d player(s), %d CPU(s) (%d slots)\n", humans, cpus, slotCount(rdram));
    g_countLogged = true;
    if (humans + cpus > 1 && humans)
        return;
    // it is over: one player is left (pose), or no player is left (the best CPU wins, or the last one to fall on a tie)
    g_ended = true;
    g_winFrames = 0;
    g_winner = humans ? lastHuman : best ? best : g_lastOut;
    std::fprintf(stderr, "[lms] winner: %s (slot %u), %d player(s) and %d CPU(s) standing\n",
                 wotm_modes4::playerOf(rdram, g_winner, n) >= 0 ? "player" : "CPU", g_winner ? rd32(rdram, g_winner + kMonsterNum) : 0u,
                 humans, cpus);
    logBook(rdram);
    if (!humans)
        leave(rdram, ctx, runtime, game);   // CPUs only: without waiting for the pose
}

// End of round (code 0 comes from lifeDeathHook): free-for-all dialog 5 with the winner
void evalFight(const Hook &h, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc != h.addr || !on() || !g_ended || GPR_U32(ctx, 5) != 0u)
    {
        h.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t ra = GPR_U32(ctx, 31), w = g_winner ? rd32(rdram, g_winner + kMonsterNum) : 0u;
    wr32(rdram, kWon0, w);
    std::fprintf(stderr, "[lms] dialog: winner in slot %u (m_playerNum %u)\n", w, rd32(rdram, slot(int(w)) + kPlayerNum));
    // displayDialog copies the camera of view m_won[0] (viewGetViewCs) into the unified view; in the free-for-all that is the player's
    // index; here m_won[0] is the slot, and a CPU's slot points to a stopped or nonexistent view (black background). The camera is the one of
    // view 0: the winner's, or the last player to fall's
    g_dialogCs = rd32(rdram, wotm::sym::viewInfo);
    g_dialogCsCalls = 2;   // translation and rotation
    if (wotm_coop::retryTest())
        wotm_coop::retryCross();   // WOTM_COOPRETRY=1: PLAY AGAIN without a keyboard
    wotm_modes4::tailDialog(rdram, ctx, runtime, 5, ra);
}
void evalChHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { evalFight(g_evalCh, rdram, ctx, runtime); }
void evalAiHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { evalFight(g_evalAi, rdram, ctx, runtime); }
void evalNoAiHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { evalFight(g_evalNoAi, rdram, ctx, runtime); }

// viewGetViewCs (leaf): the two displayDialog calls after evalFight get g_dialogCs
void viewCsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc != g_viewCs.addr || g_dialogCsCalls <= 0 || !g_dialogCs)
    {
        g_viewCs.orig(rdram, ctx, runtime);
        return;
    }
    --g_dialogCsCalls;
    ctx->r[2] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_dialogCs)));
    ctx->pc = GPR_U32(ctx, 31);
}

// userintMain: the menus opened (QUIT); the mode turns off (g_armed stays until the next menu choice)
void userintHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_userint.addr && on())
    {
        g_on = false;
        g_envRespawns = -1;
        std::fprintf(stderr, "[lms] back to the menus\n");
    }
    g_userint.orig(rdram, ctx, runtime);
}
}

void wotmLmsInstall(PS2Runtime &runtime)
{
    using namespace wotm_lms;
    const std::pair<Hook *, PS2Runtime::RecompiledFunction> hooks[] = {
        {&g_lives, &livesHook},   {&g_lifeDeath, &lifeDeathHook}, {&g_evalCh, &evalChHook},
        {&g_evalAi, &evalAiHook}, {&g_evalNoAi, &evalNoAiHook},   {&g_userint, &userintHook},
        {&g_viewCs, &viewCsHook}};
    for (const auto &[h, f] : hooks)
    {
        if (!(h->orig = runtime.lookupFunction(h->addr)))
        {
            std::fprintf(stderr, "[lms] unavailable: function 0x%08X has no hook in the runtime\n", h->addr);
            return;
        }
    }
    for (const auto &[h, f] : hooks)
        runtime.registerFunction(h->addr, f);
    if (const char *e = std::getenv("WOTM_LMS"); e && *e && wotm::settings::g_netProfile.load(std::memory_order_relaxed))
        std::fprintf(stderr, "[lms] WOTM_LMS ignored in a network match (the mode is offline only)\n");
    else if (const char *e = std::getenv("WOTM_LMS"); e && *e)
    {
        g_envRespawns = std::clamp(std::atoi(e), 0, 9);
        std::fprintf(stderr, "[lms] in the first fight (WOTM_LMS=%d)\n", g_envRespawns);
    }
}
