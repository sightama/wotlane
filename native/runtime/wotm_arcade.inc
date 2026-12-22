// wotm_arcade.inc: Arcade mode (NATIVO.md, "Arcade"), included by wotm_overrides.cpp before wotm_lms.inc.
// Plan and the owner's decisions in docs/investigacoes/2026-11-13/modo_arcade_plano.md.
//  - 5 fights in a row without going through the menus: m_inSession 0 with m_inMenus 1 repeats the session (the retail RESTART). The first 4 are
//    the challenge (m_mode 2, 1 player) or the free for all with CPUs (m_mode 3, 2 to 4 players) on a randomly drawn stage, with 1 to MAX CPUS
//    CPUs (ARCADE CPUS in the options, never more than 8 - players) growing with each fight; the 5th is the boss, Goliath Prime (stage 3) or
//    Cerebulon (stage 11), on his adventure stage (m_mode 1, the co-op campaign with 2 to 4).
//  - The fight is written into the Shell on entry to ResolveCommandLineArguments (main builds the stage from there using m_levelNum); the
//    InitPlayerLives gives each player 2 lives (1 respawn).
//  - In the first 4 the retail gameResolveLifeAndDeath (which ends the round at the first monster out) gives way to the one here: a player out
//    with a life left respawns (wotm_coop::revive), without a life is out (wotm_coop::eliminate: screen showing who is left); a CPU out leaves the scene; all players out = defeat
//    (rtReturnToShell 1), all CPUs out = the victory of the first player still standing (rtReturnToShell 0). EvaluateOnePlayerChallenge
//    and EvaluateMultiPlayerBattleStatusAI receive these codes: victory adds the tokens and marks the next fight; defeat opens the
//    adventure's defeat dialog (CONTINUE repeats the fight, QUIT goes to the menu with the tokens earned).
//  - No friendly fire: a player does not hurt a player, a CPU does not hurt a CPU (takeDamage), and CPUs do not pick each other as targets (Ai::s_attackOtherAi).
//  - Tokens (m_tokens, Shell+0x2B24): per fight, the TokenManager grandTotal (x 1 + 0.1 n in co-op) + dif x {200, 400, 600, 800};
//    the boss, dif x 1500 + 3000 + dif x 3000; dif = 10, 15 or 20 depending on the difficulty.
//  - WOTM_ARCADE=<seed>[,<fight 1-5>] starts the run at the first session (test with WOTM_MATCH, no menu).
#include <random>
#include "wotm_arcade.h"

namespace wotm_arcade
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

constexpr uint32_t kMode = kShell + 0x2C10, kBattleMode = kShell + 0x2B54, kLevelNum = kShell + 0x2BB0, kNumPlayers = kShell + 0x2BB4,
                   kNumAIsShell = kShell + 0x2BB8, kLives = kShell + 0x2BBC, kTokens = kShell + 0x2B24, kLastScore = kShell + 0x2B28,
                   kScore = kShell + 0x2B2C, kFromSave = kShell + 0x2C18, kKillTarget = kShell + 0x2A44, kMonsterSel = kShell + 0x2938,
                   kCostume = kShell + 0x2BE0, kAdvAIs = kShell + 0x29E0, kRestart = kShell + 0x2BA8, kInMenus = kShell + 0x2BD0,
                   kInSession = kShell + 0x2BCC, kPaused = kShell + 0x2BA4;
constexpr uint32_t kGameMode = kGame + 0x1203C8, kDiff = kGame + 0x1203CC, kLevelId = kGame + 0x1203D0, kGameAIs = kGame + 0x1203E0,
                   kTokenMgr = kGame + 0x11C370;
// Monster
constexpr uint32_t kCs = 0xC, kState = 0x34, kDead = 0xE8, kOut = 0xF6, kVictorious = 0xF7, kHealth = 0x44C, kVictoryState = 0x10E70;
constexpr uint32_t kPlayerNum = 0x18;
// TheGame: the fight's monsters (players and CPUs) in the m_slots slots; m_monsters[0..n) points to the players' ones
using wotm_coop::kNumSlots;
using wotm_coop::kSlots;
using wotm_coop::kSlotStride;
constexpr int kMaxSlots = wotm::fightbook::kMaxSlots;
constexpr uint32_t kSlotSize = 0x2C;   // SelectSlot: taken +0, state +4; 4 costumes per column
constexpr int kFights = 5, kBoss = 4, kMaxCpus = 7, kWinTimeout = 300;   // victory frames without kVictorious before the exit is forced

struct Fight
{
    int level = 0, cpus = 0;
    uint32_t sel[kMaxCpus] = {}, costume[kMaxCpus] = {};
};
struct Run
{
    uint32_t seed = 0;
    int players = 1, fight = 0, boss = 3, maxCpus = 3;
    Fight f[kFights];
};
Run g_run;
bool g_envDone = false;
// session state (zeroed on entry to each one)
bool g_humOut[4] = {}, g_aiOut[kMaxSlots] = {};
int g_winFrames = 0;
bool g_attackLogged = false, g_countLogged = false;

// ------------------------------------------------------------------ draw

bool columnOpen(uint8_t *rdram, int col)
{
    if (col < 1 || col > 10)
        return false;
    if (col == 1 || col == 10)   // the first and last columns unlock (initSelectSwitches)
        return rd32(rdram, wotm::sym::monsterSelectMode + uint32_t((col - 1) * 4) * kSlotSize + 4) == 1u;
    return true;
}
bool costumeUnlocked(uint8_t *rdram, int col, int c)
{
    return rd32(rdram, wotm::sym::monsterSelectMode + uint32_t((col - 1) * 4 + c) * kSlotSize + 4) == 1u;
}
int monsterOfCol(uint8_t *rdram, int col) { return int(rd32(rdram, wotm::sym::monsterNametomonsterId + 4u * uint32_t(col - 1)) >> 5); }
// the game's levelUnlocked (wotm_levelsel.inc): 10, 11, 14 and 15 via the unlock table
bool levelUnlocked(uint8_t *rdram, int level)
{
    uint32_t off = 0;
    switch (level)
    {
    case 10: off = 0x768; break;
    case 11: off = 0x73C; break;
    case 14: off = 0x710; break;
    case 15: off = 0x6E4; break;
    default: return true;
    }
    return rd32(rdram, wotm::sym::monsterSelectMode + off) != 0;
}
// The retail drops METRO with more than two monsters (the PS2's 32 MB); with monsters above 32 MB (the default) it fits with 8
// (wotm_levelsel.inc, retailSkipsMetro)
bool metroBlocked(int mode, int cpus)
{
    const char *h = std::getenv("WOTM_HIGHRAM");
    return h && h[0] == '0' && ((mode == 2 && cpus >= 2) || (mode == 3 && cpus > 0));
}
int fightMode(int players) { return players == 1 ? 2 : 3; }
uint32_t playerCostume(uint8_t *rdram, int i)
{
    return i < 2 ? rd32(rdram, kCostume + 4u * uint32_t(i)) : wotm_split4::g_extraCostume[i - 2];
}

void draw(uint8_t *rdram, uint32_t seed, int startFight)
{
    Run r;
    r.seed = seed;
    r.players = std::clamp(int(rd32(rdram, kNumPlayers)), 1, 4);
    r.fight = std::clamp(startFight, 0, kFights - 1);
    r.maxCpus = std::clamp(std::min(wotm::settings::get(wotm::settings::ArcadeCpus), 8 - r.players), 1, kMaxCpus);
    std::mt19937 rng(seed);
    r.boss = rng() & 1u ? 11 : 3;
    const int mode = fightMode(r.players);
    int pm[4], pc[4];
    for (int i = 0; i < r.players; ++i)
        pm[i] = int(rd32(rdram, kMonsterSel + 4u * uint32_t(i)) >> 5), pc[i] = int(playerCostume(rdram, i));
    int open[10], nOpen = 0;
    for (int c = 1; c <= 10; ++c)
        if (columnOpen(rdram, c))
            open[nOpen++] = c;
    std::vector<int> used;
    for (int f = 0; f < kBoss; ++f)
    {
        Fight &fi = r.f[f];
        fi.cpus = std::max(1, ((f + 1) * r.maxCpus + 3) / 4);
        std::vector<int> pool;
        for (int l = 1; l <= 15; ++l)
            if (l != 12 && l != r.boss && levelUnlocked(rdram, l) && !(l == 4 && metroBlocked(mode, fi.cpus)) &&
                std::find(used.begin(), used.end(), l) == used.end())
                pool.push_back(l);
        fi.level = pool.empty() ? 1 : pool[rng() % pool.size()];
        used.push_back(fi.level);
        // CPUs: open columns without repeating a monster in the fight as long as possible; an unlocked costume that nobody with the same monster has
        std::vector<int> cols(open, open + nOpen);
        std::shuffle(cols.begin(), cols.end(), rng);
        int cm[kMaxCpus], cc[kMaxCpus];
        for (int c = 0; c < fi.cpus; ++c)
        {
            const int col = nOpen ? cols[size_t(c) % cols.size()] : 1, m = monsterOfCol(rdram, col);
            std::vector<int> opts;
            for (int k = 0; k < 4; ++k)
            {
                bool taken = !costumeUnlocked(rdram, col, k);
                for (int i = 0; i < r.players; ++i)
                    taken = taken || (pm[i] == m && pc[i] == k);
                for (int j = 0; j < c; ++j)
                    taken = taken || (cm[j] == m && cc[j] == k);
                if (!taken)
                    opts.push_back(k);
            }
            int costume = 0;
            if (!opts.empty())
                costume = opts[rng() % opts.size()];
            else
                for (int k = 0; k < 4; ++k)
                    if (costumeUnlocked(rdram, col, k))
                    {
                        costume = k;
                        break;
                    }
            cm[c] = m, cc[c] = costume;
            fi.sel[c] = uint32_t(m) << 5;
            fi.costume[c] = uint32_t(costume);
        }
    }
    r.f[kBoss].level = r.boss;
    g_run = r;
    std::fprintf(stderr, "[arcade] run (seed %u): %d player(s), up to %d CPUs, boss on stage %d\n", seed, r.players, r.maxCpus, r.boss);
    for (int f = 0; f < kBoss; ++f)
    {
        std::fprintf(stderr, "[arcade]   fight %d: stage %d, %d CPU(s):", f + 1, r.f[f].level, r.f[f].cpus);
        for (int c = 0; c < r.f[f].cpus; ++c)
            std::fprintf(stderr, " %u:%u", r.f[f].sel[c] >> 5, r.f[f].costume[c]);
        std::fprintf(stderr, "\n");
    }
}

// Fight g_run.fight into the Shell, before ResolveCommandLineArguments and InitRTState
void writeFight(uint8_t *rdram)
{
    const Fight &fi = g_run.f[g_run.fight];
    for (uint32_t i = 4; i < 16; ++i)
        wr32(rdram, kMonsterSel + 4u * i, 0u);
    for (uint32_t i = 2; i < 12; ++i)
        wr32(rdram, kCostume + 4u * i, 0u);
    wr32(rdram, kKillTarget, 0u);
    wr32(rdram, kLevelNum, uint32_t(fi.level));
    if (g_run.fight < kBoss)
    {
        const uint32_t mode = uint32_t(fightMode(g_run.players));
        wr32(rdram, kMode, mode);
        wr32(rdram, kBattleMode, mode);
        for (int c = 0; c < fi.cpus; ++c)
        {
            wr32(rdram, kMonsterSel + 4u * uint32_t(4 + c), fi.sel[c]);
            wr32(rdram, kCostume + 4u * uint32_t(2 + c), fi.costume[c]);
        }
        wr32(rdram, kNumAIsShell, uint32_t(fi.cpus));
        std::fprintf(stderr, "[arcade] fight %d of %d: stage %d, %d CPU(s)\n", g_run.fight + 1, kFights, fi.level, fi.cpus);
        return;
    }
    // the boss: his adventure stage (m_mode 1), with the AIs from the adventure table (like screen 3 and the co-op adventureAis)
    const uint32_t level = uint32_t(fi.level), n = std::min(rd32(rdram, kAdvAIs + 4u * level), 4u);
    wr32(rdram, kMode, 1u);
    for (uint32_t i = 0; i < n; ++i)
    {
        wr32(rdram, kMonsterSel + 4u * (4u + i), rd32(rdram, wotm::sym::levelMonsters + 48u * level + 4u * i));
        wr32(rdram, kCostume + 4u * (2u + i), rd32(rdram, wotm::sym::levelMonsterModels + 16u * level + 4u * i));
    }
    wr32(rdram, kNumAIsShell, n);
    wr32(rdram, kScore, 0u);
    wr32(rdram, kFromSave, 0u);
    wr32(rdram, wotm::sym::continueDecoding, 0u);
    std::fprintf(stderr, "[arcade] fight %d of %d: the boss on stage %u (%u AI(s))\n", kFights, kFights, level, n);
}

// ------------------------------------------------------------------ end of fight

int dif(uint8_t *rdram)
{
    const int32_t d = static_cast<int32_t>(rd32(rdram, kDiff));
    return d <= 0 ? 10 : d == 1 ? 15 : 20;
}

void award(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int bonus, const char *what)
{
    // TheGame::m_tokens[4] (stride 0x1004): each player credits their own (buildings destroyed, items used)
    const int n = g_run.players;
    int64_t total = 0;
    for (int i = 0; i < n; ++i)
        total += static_cast<int32_t>(call(rdram, ctx, runtime, fn::grandTotal__12TokenManager, {kTokenMgr + 0x1004u * uint32_t(i)}));
    const int64_t fromFight = std::max<int64_t>(0, std::llround(double(total) * (n > 1 ? 1.0 + 0.1 * n : 1.0)));
    const int64_t sum = fromFight + bonus;
    const int64_t tokens = std::min<int64_t>(int64_t(rd32(rdram, kTokens)) + sum, 0x7FFFFFFF);
    wr32(rdram, kTokens, uint32_t(tokens));
    wr32(rdram, kLastScore, uint32_t(sum));
    std::fprintf(stderr, "[arcade] %s: %lld tokens (fight %lld + bonus %d); total %lld\n", what, (long long)sum, (long long)fromFight, bonus,
                 (long long)tokens);
}

// The next session without going through the menus: the writes of the pause menu's RESTART (wotm_levelreload.inc)
void nextSession(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t cont = rd32(rdram, kShell + 0x2B48);
    wr32(rdram, kShell + 0x2B40, cont);
    wr32(rdram, kShell + 0x2B44, cont);
    wr32(rdram, kShell + 0x2B4C, 0);
    wr32(rdram, kShell + 0x2B50, 0);
    wr32(rdram, kRestart, 1);
    wr32(rdram, kInMenus, 1);
    wr32(rdram, kInSession, 0);
    wr32(rdram, kPaused, 0);
    if (!rd32(rdram, kGame + 0x1204C0 + 0x109C))
        call(rdram, ctx, runtime, fn::snd_StopAllSounds, {0u});
    wr32(rdram, wotm::sym::gExitDialog, 0);
    wotm_training::g_inFight = false;
}

// The run is over (victory over the boss): back to the menus
void finish(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    wr32(rdram, kInSession, 0);
    wr32(rdram, kInMenus, 0);
    wr32(rdram, kPaused, 0);
    if (!rd32(rdram, kGame + 0x1204C0 + 0x109C))
        call(rdram, ctx, runtime, fn::snd_StopAllSounds, {0u});
    wr32(rdram, wotm::sym::gExitDialog, 0);
    wotm_training::g_inFight = false;
    g_on = false;
    std::fprintf(stderr, "[arcade] run won; tokens %u\n", rd32(rdram, kTokens));
}

// The ending movies, as at the end of the adventure: Shell::GenesisMovie (with the co-op genesisHook, each partner's movie) puts
// player 1's hero ending in the queue (needOutro), which leads to the credits; the return from the menus plays them before screen 1. A hero without
// a movie of his own (custom, boss) goes straight to the credits.
void ending(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    call(rdram, ctx, runtime, fn::GenesisMovie__5Shell, {uint32_t(kShell)});
    if (!rd32(rdram, wotm::sym::nextMovie))
        wr32(rdram, wotm::sym::nextMovie, 19u);
    std::fprintf(stderr, "[arcade] ending: movie %u and the credits\n", rd32(rdram, wotm::sym::nextMovie));
}

// ------------------------------------------------------------------ hooks

struct Hook
{
    uint32_t addr;
    PS2Runtime::RecompiledFunction orig;
};
Hook g_loadScreen{fn::DisplayLoadBackground__5Shellb};
Hook g_resolveArgs{fn::ResolveCommandLineArguments__FiPPc}, g_lives{fn::InitPlayerLives__5Shell}, g_aiGlobal{fn::globalInit__2Ai},
    g_lifeDeath{fn::gameResolveLifeAndDeath__7TheGame}, g_evalCh{fn::EvaluateOnePlayerChallengeStatus__5Shelli},
    g_evalAi{fn::EvaluateMultiPlayerBattleStatusAI__5Shelli}, g_evalStory{fn::EvaluateOnePlayerStoryStatus__5Shelli},
    g_takeDamage{fn::takeDamage__7MonsterfbP7Monster}, g_userint{fn::userintMain__Fv};

bool on() { return g_on.load(std::memory_order_relaxed); }

// WOTM_ARCADE=<seed>[,<fight 1-5>]: the first session's run (once)
bool envStart(uint32_t &seed, int &fight)
{
    if (g_envDone)
        return false;
    g_envDone = true;
    const char *e = std::getenv("WOTM_ARCADE");
    if (!e || !*e || wotm::settings::g_netProfile.load(std::memory_order_relaxed))   // offline only: its state is not in the lobby config
        return false;
    char *end = nullptr;
    seed = uint32_t(std::strtoul(e, &end, 10));
    fight = end && *end == ',' ? std::atoi(end + 1) - 1 : 0;
    return true;
}

// Draws and starts the run the menu armed, or the one WOTM_ARCADE asks for, if none is on; true while a run is on
bool startRun(uint8_t *rdram)
{
    uint32_t seed = 0;
    int start = 0;
    if (!on() && g_armed.exchange(false))
    {
        draw(rdram, uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()), 0);
        g_on = true;
    }
    else if (!on() && envStart(seed, start))
    {
        draw(rdram, seed, start);
        g_on = true;
    }
    return on();
}

void resolveArgsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    // only each session's call; the first is the boot one (main, before the menus) and is left out
    static bool booted = false;
    const bool session = booted;
    booted = true;
    if (ctx->pc == g_resolveArgs.addr && session)
    {
        if (startRun(rdram))
        {
            std::fill(std::begin(g_humOut), std::end(g_humOut), false);
            std::fill(std::begin(g_aiOut), std::end(g_aiOut), false);
            g_winFrames = 0;
            g_attackLogged = false;
            g_countLogged = false;
            writeFight(rdram);
        }
    }
    g_resolveArgs.orig(rdram, ctx, runtime);
}

// Shell::DisplayLoadBackground: the loading screen's poster comes from m_levelNum, and the game shows it before
// ResolveCommandLineArguments, where writeFight sets the fight's stage: at the end of EvaluateGameStatus (m_restart: the next fight and
// CONTINUE) and on menu screen 99 (the first fight, with the run only armed: it is drawn here, and resolveArgsHook finds it on). So the
// fight's stage goes in first. A WOTM_ARCADE run starts in a WOTM_MATCH fight, which shows no loading screen before its first fight.
// Ported from Yan Moura's upstream ac568e13
void loadScreenHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_loadScreen.addr && GPR_U32(ctx, 5) == 0u)
    {
        if (startRun(rdram))
        {
            const uint32_t was = rd32(rdram, kLevelNum);
            wr32(rdram, kLevelNum, uint32_t(g_run.f[g_run.fight].level));
            std::fprintf(stderr, "[arcade] loading screen of fight %d: stage %d (was %u)\n", g_run.fight + 1, g_run.f[g_run.fight].level, was);
        }
    }
    g_loadScreen.orig(rdram, ctx, runtime);
}

// Shell::InitPlayerLives (leaf): 2 lives per player, 1 respawn per fight
void livesHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_lives.addr && on())
    {
        for (uint32_t i = 0; i < 4; ++i)
            wr32(rdram, kLives + 4u * i, 2u);
        ctx->pc = GPR_U32(ctx, 31);
        return;
    }
    g_lives.orig(rdram, ctx, runtime);
}

// Ai::globalInit: the CPUs in the first 4 fights do not pick each other as targets (AiSeek skips those with m_playerNum 2)
void aiGlobalHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const bool entry = ctx->pc == g_aiGlobal.addr;
    const uint32_t ra = GPR_U32(ctx, 31);
    g_aiGlobal.orig(rdram, ctx, runtime);
    if (entry && ctx->pc == ra && on() && g_run.fight < kBoss)
    {
        wr32(rdram, wotm::sym::x_2Ai_s_attackOtherAi, 0u);
        if (!g_attackLogged)
            std::fprintf(stderr, "[arcade] CPUs only against the players\n");
        g_attackLogged = true;
    }
}

bool standing(uint8_t *rdram, uint32_t m)
{
    return m && !rd8(rdram, m + kOut) && !rd32(rdram, m + kDead) && rdF(rdram, m + kHealth) > 0.f;
}

void hide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
{
    call(rdram, ctx, runtime, fn::hierSetCsDrawMe__FP3_csUc, {rd32(rdram, m + kCs), 0u});
    call(rdram, ctx, runtime, fn::setShadowOnOff__7Monsterb, {m, 0u});
}

void leave(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t game, int code)
{
    if (rd32(rdram, wotm::sym::gRtReturn))
        return;
    call(rdram, ctx, runtime, fn::rtReturnToShell__Fii, {uint32_t(code), 0x1Eu});
    call(rdram, ctx, runtime, fn::fadeOut__7TheGamei, {game, 4u});
}

// TheGame::gameResolveLifeAndDeath in the first 4 fights (m_mode 2 and 3): the round only ends when one whole side falls
void lifeDeathHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int32_t gm = static_cast<int32_t>(rd32(rdram, kGameMode));
    if (ctx->pc != g_lifeDeath.addr || !on() || g_run.fight >= kBoss || (gm != 2 && gm != 3))
    {
        g_lifeDeath.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t game = GPR_U32(ctx, 4);
    ctx->pc = GPR_U32(ctx, 31);
    if (rd32(rdram, wotm::sym::gRtReturn))
        return;
    const int n = g_run.players;
    int humans = 0;
    for (int i = 0; i < n; ++i)
    {
        const uint32_t m = monster(rdram, i);
        if (!m || g_humOut[i])
            continue;
        if (rd8(rdram, m + kOut))
        {
            const int lives = static_cast<int32_t>(rd32(rdram, kLives + 4u * uint32_t(i)));
            if (lives > 1)
                wotm_coop::revive(rdram, ctx, runtime, i, lives - 1);
            else
            {
                // monster hidden and the screen rebuilt with whoever remains (1 full screen, 2 halves, 3 in the 3-player layout), as
                // in the adventure; the next fight's Shell::InitPlayers restores the starting screen
                g_humOut[i] = true;
                wotm_coop::eliminate(rdram, ctx, runtime, i, n);
                std::fprintf(stderr, "[arcade] player %d out of the fight\n", i + 1);
                continue;
            }
        }
        ++humans;
    }
    if (!humans)
    {
        std::fprintf(stderr, "[arcade] fight %d lost\n", g_run.fight + 1);
        leave(rdram, ctx, runtime, game, 1);
        return;
    }
    int cpus = 0;
    const int cap = wotm_bigfight::past16Active() ? kMaxSlots : int(wotm::bigfight::kRetailSlots);
    const int slots = std::min(int(rd32(rdram, kNumSlots)), cap);
    for (int s = 0; s < slots; ++s)
    {
        const uint32_t m = wotm::bigfight::slotAddr(kGame, uint32_t(s));
        if (g_aiOut[s] || wotm_modes4::playerOf(rdram, m, n) >= 0)
            continue;
        if (rd8(rdram, m + kOut))
        {
            g_aiOut[s] = true;
            hide(rdram, ctx, runtime, m);
            wr32(rdram, m + kPlayerNum, 0u);   // like endurance: out of the target counts and the HUD
            std::fprintf(stderr, "[arcade] CPU (slot %d) out of the fight\n", s);
            continue;
        }
        ++cpus;
    }
    if (!g_countLogged)
        std::fprintf(stderr, "[arcade] on the field: %d player(s), %d CPU(s) (%d slots)\n", humans, cpus, slots);
    g_countLogged = true;
    if (cpus)
    {
        g_winFrames = 0;
        return;
    }
    // victory: the pose of the first player still standing (retail mode 1's model); without it within kWinTimeout frames, exit anyway
    uint32_t p = 0;
    for (int i = 0; i < n && !p; ++i)
        if (!g_humOut[i] && standing(rdram, monster(rdram, i)))
            p = monster(rdram, i);
    if (++g_winFrames > kWinTimeout || (p && rd8(rdram, p + kVictorious)))
    {
        std::fprintf(stderr, "[arcade] fight %d won (%s, frame %d)\n", g_run.fight + 1,
                     p && rd8(rdram, p + kVictorious) ? "pose" : "no pose", g_winFrames);
        leave(rdram, ctx, runtime, game, 0);
        return;
    }
    if (p)
    {
        // StateVictory::transitionOK in m_mode 2 and 3 only lets go once the Shell's m_killTarget is reached (arcade leaves it 0): the
        // test runs with m_mode 1, the adventure's
        const uint32_t st = rd32(rdram, p + kState) & 0x1FFFFFFFu;
        bool ok = false;
        if (st >= 0x1000u && rd32(rdram, st) != 0x40u)
        {
            wr32(rdram, kGameMode, 1u);
            ok = call(rdram, ctx, runtime, fn::transitionOK__12StateVictory, {p + kVictoryState}) != 0;
            wr32(rdram, kGameMode, uint32_t(gm));
        }
        if (ok)
        {
            call(rdram, ctx, runtime, fn::enterNewState__7MonsterP12MonsterState, {p, p + kVictoryState});
            std::fprintf(stderr, "[arcade] victory pose (frame %d)\n", g_winFrames);
        }
    }
}

// End of round in the first 4 fights (the codes come from lifeDeathHook): 0 victory, 1 defeat
void evalFight(const Hook &h, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int32_t r = static_cast<int32_t>(GPR_U32(ctx, 5));
    if (ctx->pc != h.addr || !on() || g_run.fight >= kBoss || (r != 0 && r != 1))
    {
        h.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t ra = GPR_U32(ctx, 31);
    if (r == 0)
    {
        static constexpr int kBonus[kBoss] = {200, 400, 600, 800};
        char what[32];
        std::snprintf(what, sizeof what, "fight %d", g_run.fight + 1);
        award(rdram, ctx, runtime, dif(rdram) * kBonus[g_run.fight], what);
        ++g_run.fight;
        nextSession(rdram, ctx, runtime);
        ctx->pc = ra;
        return;
    }
    // defeat: the adventure dialog (CONTINUE reloads adventure stage 1, which resolveArgsHook swaps for this fight; QUIT goes to the
    // menu, where userintHook ends the run)
    wr32(rdram, kMode, 1u);
    wr32(rdram, kLevelId, 1u);
    std::fprintf(stderr, "[arcade] defeat in fight %d: CONTINUE or QUIT\n", g_run.fight + 1);
    if (wotm_coop::retryTest())
        wotm_coop::retryCross();   // WOTM_COOPRETRY=1: CONTINUE without a keyboard
    wotm_modes4::tailDialog(rdram, ctx, runtime, 1, ra);
}
void evalChHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { evalFight(g_evalCh, rdram, ctx, runtime); }
void evalAiHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime) { evalFight(g_evalAi, rdram, ctx, runtime); }

// End of round for the boss (adventure): victory ends the run; the rest (respawning, the defeat dialog) is the retail's and the co-op's
void evalStoryHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_evalStory.addr && on() && g_run.fight == kBoss)
    {
        const int32_t r = static_cast<int32_t>(GPR_U32(ctx, 5));
        const bool won = r == 0 || r == 4 ||
                         (r == 1 && call(rdram, ctx, runtime, fn::GetNumAIsAlive__7TheGame, {uint32_t(kGame)}) == 0u);
        if (won)
        {
            const uint32_t ra = GPR_U32(ctx, 31);
            const int d = dif(rdram);
            award(rdram, ctx, runtime, d * 1500 + 3000 + d * 3000, "boss");
            finish(rdram, ctx, runtime);
            ending(rdram, ctx, runtime);
            ctx->pc = ra;
            return;
        }
    }
    g_evalStory.orig(rdram, ctx, runtime);
}

// Monster::takeDamage(this, float, bool, Monster *src): no friendly fire (player x player, CPU x CPU)
// side of monster m: 0 player, 1 CPU, -1 other (vehicle, stage object)
int sideOf(uint8_t *rdram, uint32_t m)
{
    if (wotm_modes4::playerOf(rdram, m, g_run.players) >= 0)
        return 0;
    const uint32_t cap = wotm_bigfight::past16Active() ? uint32_t(kMaxSlots) : wotm::bigfight::kRetailSlots;
    const uint32_t slots = std::min<uint32_t>(rd32(rdram, kNumSlots), cap);
    return wotm::bigfight::slotOfAddr(kGame, m, slots, wotm_bigfight::past16Active()) >= 0 ? 1 : -1;
}
void takeDamageHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_takeDamage.addr && on())
    {
        const uint32_t victim = GPR_U32(ctx, 4) & 0x1FFFFFFFu, src = GPR_U32(ctx, 6) & 0x1FFFFFFFu;
        if (src && victim != src)
        {
            const int v = sideOf(rdram, victim), s = sideOf(rdram, src);
            if (v >= 0 && v == s)
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
        }
    }
    g_takeDamage.orig(rdram, ctx, runtime);
}

// userintMain: the menus opened (QUIT, the end of the run); the run is over
void userintHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_userint.addr && on())
    {
        g_on = false;
        std::fprintf(stderr, "[arcade] back to the menus in fight %d; tokens %u\n", g_run.fight + 1, rd32(rdram, kTokens));
    }
    g_userint.orig(rdram, ctx, runtime);
}
}

void wotmArcadeInstall(PS2Runtime &runtime)
{
    using namespace wotm_arcade;
    const std::pair<Hook *, PS2Runtime::RecompiledFunction> hooks[] = {
        {&g_loadScreen, &loadScreenHook}, {&g_resolveArgs, &resolveArgsHook}, {&g_lives, &livesHook}, {&g_aiGlobal, &aiGlobalHook},
        {&g_lifeDeath, &lifeDeathHook},     {&g_evalCh, &evalChHook},     {&g_evalAi, &evalAiHook},
        {&g_evalStory, &evalStoryHook},     {&g_takeDamage, &takeDamageHook}, {&g_userint, &userintHook}};
    for (const auto &[h, f] : hooks)
    {
        if (!(h->orig = runtime.lookupFunction(h->addr)))
        {
            std::fprintf(stderr, "[arcade] unavailable: function 0x%08X has no hook in the runtime\n", h->addr);
            return;
        }
    }
    for (const auto &[h, f] : hooks)
        runtime.registerFunction(h->addr, f);
    if (const char *e = std::getenv("WOTM_ARCADE"); e && *e)
        std::fprintf(stderr, "[arcade] run at the first session (WOTM_ARCADE=%s)\n", e);
}
