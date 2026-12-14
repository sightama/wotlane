// Campaign (adventure, mode 1) with 2 to 4 players (NATIVO.md, "Co-op campaign for 2 to 4 players"). Included by wotm_overrides.cpp after
// wotm_modes4.inc, whose hooks (and those of wotm_split4.inc) these wrap. Applies with the Shell's m_mode 1 and 2 to 4 players
// (m_numPlayers), set by the ADVENTURE row of the multiplayer list (wotm_mainmenu.inc, wotm_padsel.inc); the retail 1-player adventure
// never has m_numPlayers above 1, so it stays as it was.
//   - Screen: TheGame::gameReestablishViews only splits in modes 3, 6 and 7. During the call m_gameMode is 3: with 2 players the
//     retail halves (and the cinema toggle, which looks at m_numMonsters 2, works as in versus), with 3 and 4 the quadrants of
//     wotm_split4.inc (splitPlayers accepts mode 1 with 3 and 4). No unified view (the close-combat camera would join two
//     allies): with 2 players SetOkToUnify leaves everyone's m_camUnify at 0, as split4 does with 3 and 4.
//   - Spawn: players 2 to 4 (and whoever respawns) next to P1 (or the first ally in the stage), on the row beside them and facing the
//     same way, with the floor (hdHatTest) checked. With no valid spot: the stage point (in mode 1 list 0 has a single point, and the 3-Mile crater is
//     a fixed point; two monsters on the same point: the push gives NaN), and whoever lands within 120 of another goes to a point around it.
//   - Cinemas: when the script positions or animates P1, the other players go beside them and play the same animation.
//   - Lives: each player has their own (Shell::m_lives[i], InitPlayerLives already fills all 4). TheGame::gameResolveLifeAndDeath (case
//     1): a dead player (m_unkF6) with more than one life respawns right there (playerInit, lives warning on the HUD of their view), without returning to the Shell
//     or fading the screen; on the last life, with another player in the stage, they are out until the end of it (monster hidden); the last one returns to the Shell
//     (rtReturnToShell 1). Victory (stages with no ending script) when the AIs are gone: the pose belongs to the first living player.
//     Shell::EvaluateOnePlayerStoryStatus with r = 1 does the same; nobody in the stage: dialogue 1 (game over, as in retail), as the tail.
//   - Screen with whoever is left: view v shows the v-th player still in (camera, m_cameraView, m_viewSlot); 1 in full screen, 2 in
//     halves, 3 in the 3 layout. The HUD (bar positions, icons of the other players) and the green pick-up (enableHighlights) see the
//     m_monsters in that order during the call.
//   - Stage 1: no hint boxes and no tutorial power-ups.
//   - Tokyo and the 3-Mile crater: the ending, the abduction and the trip to the fixed point apply to the first one still in and take the others along.
//   - Points: TokenManager::grandTotal called by EvaluateOnePlayerStoryStatus (stage points, battle tokens) returns player 1's tokens
//     times 1.2 (2 players), 1.3 (3) or 1.4 (4).
//   - Shell::InitPlayers (stage start, retry, boss step): everyone is back in the stage.

#include "wotm_lms.h"   // last monster standing: the screen with whoever is left (viewPlayers) and the spawn screen on PLAY AGAIN

namespace wotm_arcade
{
bool on();   // wotm_arcade.inc: the WOTM_COOPKILL script also applies in arcade fights
}

namespace wotm_coop
{
using wotm_modes4::call;
using wotm_modes4::monster;
using wotm_modes4::rd32;
using wotm_modes4::rd8;
using wotm_modes4::wr32;
using wotm_split4::kGame;
using wotm_split4::kShell;
using wotm_split4::rdF;
using wotm_split4::wrF;
namespace fn = wotm::fn;

constexpr uint32_t kNumPlayers = kShell + 0x2BB4, kMode = kShell + 0x2C10, kLives = kShell + 0x2BBC, kInSession = kShell + 0x2BCC;
constexpr uint32_t kMonsters = kGame + 0x120380, kGameMode = kGame + 0x1203C8, kLevelId = kGame + 0x1203D0, kNumAIs = kGame + 0x1203E0,
                   kSlots = kGame + 0xB80, kSlotStride = 0x11190, kNumSlots = kGame + 0x1203D4;
constexpr uint32_t kHudStride = 0x2E0, kViewSlot = kGame + 0x1203E8;
// Monster
constexpr uint32_t kCs = 0xC, kState = 0x34, kDead = 0xE8, kOut = 0xF6, kVictorious = 0xF7, kHealth = 0x44C, kCameraView = 0x6CD8,
                   kCamUnify = 0x7970, kVictoryState = 0x10E70;

// Players in the campaign right now (2 to 4; 0 = not a co-op campaign)
int players(uint8_t *rdram)
{
    const int32_t n = static_cast<int32_t>(rd32(rdram, kNumPlayers));
    return wotm_split4::g_players && rd32(rdram, kMode) == 1u && n >= 2 && n <= 4 ? n : 0;
}

bool g_out[4] = {};
bool g_dbgLog = false;                                // diagnostics (WOTM_COOPLOG), at the end of the file
void dbgSchedule(const char *tag, uint32_t frames);
void dbgTick(uint8_t *rdram);
// What initPlayersHook left for after InitPlayers (paused midway: initPlayersAfter in okToUnifyHook)
struct InitAfter
{
    bool on = false, remapped = false, was[4] = {};
} g_initAfter;
void initPlayersAfter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const bool was[4], bool remapped);
uint32_t dbgRd16(uint8_t *rdram, uint32_t a) { return uint32_t(rdram[a & 0x1FFFFFFFu]) | uint32_t(rdram[(a + 1) & 0x1FFFFFFFu]) << 8; }

int inFight(int n, int except)
{
    int k = 0;
    for (int j = 0; j < n; ++j)
        k += j != except && !g_out[j];
    return k;
}

// Screen with whoever is left (g_views views; 0 = the spawn screen). When someone leaves, view v shows player g_map[v] (the ones
// still in, in order): camera v follows them (SetCameraToFollowMonster writes m_cameraView = v, so the controls and the HUD
// messages go along) and HUD v shows their bar (m_viewSlot[v]). 1 player: full screen (view 0 on viewDef[0], viewport 0);
// 2: the retail halves (viewDef[1] and [2], viewports 1 and 2); 3 (of 4): the split4 3 layout (strip at the bottom).
int g_views = 0, g_map[4] = {};
// Players of the rebuilt screen: those of the co-op campaign or, with someone out in an arcade fight (m_mode 2 and 3), those of the arcade
int viewPlayers(uint8_t *rdram)
{
    if (const int n = players(rdram))
        return n;
    const int32_t n = static_cast<int32_t>(rd32(rdram, kNumPlayers));
    return g_views && (wotm_arcade::on() || wotm_lms::on()) && n >= 1 && n <= 4 ? n : 0;
}
uint32_t g_viewSlotSaved[4] = {};

uint32_t layoutDef(int v)
{
    if (g_views == 1)
        return wotm::sym::viewDef;
    if (g_views == 2)
        return wotm::sym::viewDef + wotm_split4::kDefSize * uint32_t(1 + v);
    return wotm_split4::kQuadDefs + wotm_split4::kDefSize * uint32_t(v);
}
uint32_t layoutViewport(int v) { return g_views == 1 ? 0u : 1u + (uint32_t(v) & 1u); }

// Every frame (okToUnify) and after every change: cameras on the map's players and views in the layout (endCinema,
// viewToggleSplitScreen and split4 rebuild them their own way). Skipped in a cinema and in the unified view (with 1 player it always applies).
void applyLayout(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (!g_views || wotm_split4::g_cinemaFull || (g_views > 1 && rd32(rdram, wotm::sym::gUseUnifiedView)))
        return;
    for (int v = 0; v < g_views; ++v)
    {
        const uint32_t m = monster(rdram, g_map[v]), cam = wotm_split4::camera(v);
        if (m && (rd32(rdram, cam + wotm_split4::kCamMonster) & 0x1FFFFFFFu) != m)
        {
            wr32(rdram, cam + wotm_split4::kCamPov, 0u);   // SetCameraToFollowMonster reloads the current POV
            call(rdram, ctx, runtime, fn::SetCameraToFollowMonster__7CamerasiP7Monster, {uint32_t(v), m});
        }
        if (m >= kSlots)
            wr32(rdram, kViewSlot + 4u * uint32_t(v), (m - kSlots) / kSlotStride);
    }
    const uint32_t vi = wotm::sym::viewInfo;
    bool same = rd32(rdram, wotm::sym::viewNumViews) == uint32_t(g_views);
    for (int v = 0; v < g_views && same; ++v)
        same = rd32(rdram, vi + 0x14u * uint32_t(v) + 4) == layoutDef(v) && rd32(rdram, vi + 0x14u * uint32_t(v) + 8) == layoutViewport(v);
    if (same)
        return;
    wr32(rdram, wotm::sym::viewNumViews, uint32_t(g_views));
    for (int v = 0; v < g_views; ++v)
    {
        wr32(rdram, vi + 0x14u * uint32_t(v) + 8, layoutViewport(v));
        wotm_split4::applyDef(rdram, ctx, runtime, uint32_t(v), layoutDef(v));
        if (g_dbgLog)
        {
            const uint32_t d = layoutDef(v);
            std::fprintf(stderr, "[cooplog] applyDef view %d def %x: planes0 %.2f/%.2f/%.2f %.2f/%.2f/%.2f pc %x\n", v, d, rdF(rdram, d + 0x30),
                         rdF(rdram, d + 0x34), rdF(rdram, d + 0x38), rdF(rdram, d + 0x40), rdF(rdram, d + 0x44), rdF(rdram, d + 0x48), ctx->pc);
        }
    }
}

// Player i is out until the end of the stage: monster hidden and the screen rebuilt with whoever is still in
void eliminate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int i, int n)
{
    g_out[i] = true;
    wr32(rdram, kLives + 4u * uint32_t(i), 0u);
    if (const uint32_t m = monster(rdram, i))
    {
        call(rdram, ctx, runtime, fn::hierSetCsDrawMe__FP3_csUc, {rd32(rdram, m + kCs), 0u});
        call(rdram, ctx, runtime, fn::setShadowOnOff__7Monsterb, {m, 0u});
    }
    int r = 0, map[4] = {};
    for (int j = 0; j < n; ++j)
        if (!g_out[j] && monster(rdram, j))
            map[r++] = j;
    std::fprintf(stderr, "[coop] player %d out of lives: out until the end of the stage (%d left)\n", i + 1, r);
    if (r < 1)
        return;
    if (!g_views)
        for (int v = 0; v < 4; ++v)
            g_viewSlotSaved[v] = rd32(rdram, kViewSlot + 4u * uint32_t(v));
    g_views = r;
    std::copy(map, map + 4, g_map);
    wotm_split4::g_coopViews = r;
    if (r == 3)
        wotm_split4::writeQuadDefs(rdram, 3);
    wr32(rdram, wotm::sym::viewNumViews, 0u);   // forces applyLayout to rebuild the views
    applyLayout(rdram, ctx, runtime);
    std::fprintf(stderr, "[coop] screen with %d view(s):", r);
    for (int v = 0; v < r; ++v)
        std::fprintf(stderr, " %d=player %d", v, map[v] + 1);
    std::fprintf(stderr, "\n");
    char tag[48];
    std::snprintf(tag, sizeof tag, "after P%d left", i + 1);
    dbgSchedule(tag, 90);
}

bool placeBeside(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m, int who, float ax, float ay, float az, float rx,
                 float ry, uint32_t mat);
void sideOf(uint8_t *rdram, uint32_t mat, float &rx, float &ry);
int anchorFor(uint8_t *rdram, int who, int n);

// Respawns player i (playerInit: full health, where they fell) without returning to the Shell or fading the screen, and puts them beside the
// first ally still in the stage (with no spot with floor there, they stay where playerInit left them)
void revive(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int i, int lives)
{
    const uint32_t m = monster(rdram, i);
    wr32(rdram, kLives + 4u * uint32_t(i), uint32_t(lives));
    call(rdram, ctx, runtime, fn::playerInit__7Monster, {m});
    if (const int a = anchorFor(rdram, i, players(rdram)); a >= 0)
    {
        const uint32_t acs = rd32(rdram, monster(rdram, a) + kCs) & 0x1FFFFFFFu;
        float rx, ry;
        sideOf(rdram, acs + 0x20, rx, ry);
        const bool ok = placeBeside(rdram, ctx, runtime, m, i, rdF(rdram, acs + 0x10), rdF(rdram, acs + 0x14), rdF(rdram, acs + 0x18), rx, ry,
                                    acs + 0x20);
        std::fprintf(stderr, "[coop] player %d respawns %s player %d\n", i + 1, ok ? "beside" : "far away (no spot with floor) from", a + 1);
    }
    applyLayout(rdram, ctx, runtime);   // playerInit may have given camera i back to player i
    const uint32_t hud = g_views ? rd32(rdram, m + kCameraView) : uint32_t(i);   // the HUD of their view
    if (lives <= 2 && hud < 4u)
        call(rdram, ctx, runtime, fn::addMessage__3Hudii, {kGame + kHudStride * hud, lives == 1 ? 0x26u : 0x25u, 0u});
    if (rd32(rdram, wotm::sym::gUseUnifiedView))
        call(rdram, ctx, runtime, fn::LeaveUnifiedView__7CamerasUi, {0xCu});
    std::fprintf(stderr, "[coop] player %d is back (%d lives)\n", i + 1, lives);
}

struct Hook
{
    uint32_t addr;
    PS2Runtime::RecompiledFunction orig;
};

Hook g_reestablish{fn::gameReestablishViews__7TheGame}, g_okToUnify{fn::SetOkToUnify__7TheGame},
    g_startPoint{fn::gameGetStartPoint__7TheGameP7Monster}, g_resolve{fn::gameResolveLifeAndDeath__7TheGame},
    g_evalStory{fn::EvaluateOnePlayerStoryStatus__5Shelli}, g_grandTotal{fn::grandTotal__12TokenManager}, g_initPlayers{fn::InitPlayers__5Shell};

// ------------------------------------------------------------------ screen

void reestablishHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const bool on = ctx->pc == g_reestablish.addr && players(rdram) && rd32(rdram, kGameMode) == 1u;
    if (!on)
    {
        g_reestablish.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t ra = GPR_U32(ctx, 31);
    wr32(rdram, kGameMode, 3u);
    g_reestablish.orig(rdram, ctx, runtime);
    if (ctx->pc != ra)
        std::fprintf(stderr, "[coop] gameReestablishViews did not return to the caller\n");
    wr32(rdram, kGameMode, 1u);
    static int s_logged = 0;
    if (s_logged != players(rdram))
    {
        s_logged = players(rdram);
        std::fprintf(stderr, "[coop] %d-player campaign: split screen\n", s_logged);
    }
}

// Hud::update with the screen rebuilt. It picks the bar positions from m_numMonsters (2: half screen; otherwise: full screen, +0x100
// on the HUD) and addHealthIndicators puts a life icon for each m_monsters[0 .. m_numMonsters) with m_playerNum != 0 that is not the HUD's
// owner (the other players; the AIs come from another list). During the call: m_numMonsters = views with 1 or 2, m_monsters with whoever is
// still in at the front and whoever left with m_playerNum 0 (no icon). If the call pauses midway, everything is restored at the start of the next frame
// (okToUnify) or before the life and death hooks.
constexpr uint32_t kNumMonsters = kGame + 0x1203D8, kPlayerNum = 0x18;
Hook g_hudUpdate{fn::update__3Hud};
struct HudSwap
{
    bool on = false;
    uint32_t numMonsters = 0, monsters[4] = {}, playerNum[4] = {};
} g_hudSwap;
void hudRestore(uint8_t *rdram)
{
    if (!g_hudSwap.on)
        return;
    g_hudSwap.on = false;
    wr32(rdram, kNumMonsters, g_hudSwap.numMonsters);
    for (uint32_t i = 0; i < 4; ++i)
        wr32(rdram, kMonsters + 4u * i, g_hudSwap.monsters[i]);
    for (uint32_t i = 0; i < 4; ++i)
        if (const uint32_t m = g_hudSwap.monsters[i] & 0x1FFFFFFFu; m >= kSlots)
            wr32(rdram, m + kPlayerNum, g_hudSwap.playerNum[i]);
}
void hudUpdateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_hudUpdate.addr && g_views ? viewPlayers(rdram) : 0;
    if (!n)
    {
        g_hudUpdate.orig(rdram, ctx, runtime);
        return;
    }
    hudRestore(rdram);
    const uint32_t ra = GPR_U32(ctx, 31);
    // In the unified view with m_numMonsters 2 (the versus victory pose) rtMain calls the update of HUDs 0 and 1; with a single view,
    // HUD 1 belongs to whoever left and would write their "WINS n" on the full screen
    if (g_views == 1 && (GPR_U32(ctx, 4) & 0x1FFFFFFFu) == kGame + kHudStride)
    {
        ctx->pc = ra;
        return;
    }
    g_hudSwap.on = true;
    g_hudSwap.numMonsters = rd32(rdram, kNumMonsters);
    for (uint32_t i = 0; i < 4; ++i)
    {
        g_hudSwap.monsters[i] = rd32(rdram, kMonsters + 4u * i);
        const uint32_t m = g_hudSwap.monsters[i] & 0x1FFFFFFFu;
        g_hudSwap.playerNum[i] = m >= kSlots ? rd32(rdram, m + kPlayerNum) : 0u;
    }
    if (g_views <= 2)
        wr32(rdram, kNumMonsters, uint32_t(g_views));
    int k = 0;
    for (int v = 0; v < g_views; ++v)
        wr32(rdram, kMonsters + 4u * uint32_t(k++), g_hudSwap.monsters[g_map[v]]);
    for (int j = 0; j < n; ++j)
        if (g_out[j])
        {
            wr32(rdram, kMonsters + 4u * uint32_t(k++), g_hudSwap.monsters[j]);
            if (const uint32_t m = g_hudSwap.monsters[j] & 0x1FFFFFFFu; m >= kSlots)
                wr32(rdram, m + kPlayerNum, 0u);
        }
    g_hudUpdate.orig(rdram, ctx, runtime);
    if (ctx->pc == ra)
        hudRestore(rdram);
}

// Hud::drawBossHealthBar(hud, pct): each view's addHealthIndicators calls it with that view's HUD, and it puts the bar (_cs at +0xFC of the
// HUD) at (0, 170, -91) from camera 0 (in the unified view, from camera 2). Only HUD 0 has the bar (+0xFC of HUD 1 is a _cs with no node). In split
// screen it is as wide as the full screen and runs past both edges of the half, and the drawing discards it. Outside the unified view, during
// the call camera 0's _cs becomes that of the HUD's view camera; afterwards the real bar (the first +0xFC with a node) goes to where the
// call put this HUD's, with the distance to the camera doubled (half the size, same height on screen), and lights up or goes out with it.
// rtMain draws each view right after its addHealthIndicators.
constexpr uint32_t kCameras = wotm::sym::x_7Cameras_m_cameras, kCamStride = 0xEB0, kCamCs = 0xCF0, kHudBossCs = 0xFC;
Hook g_bossBar{fn::drawBossHealthBar__3Hudf};
void bossBarHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t hud = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
    const int views = g_views ? g_views : std::min(players(rdram), 4);   // 0: everyone's screen, with nobody out
    const uint32_t v = ctx->pc == g_bossBar.addr && views > 1 && !rd32(rdram, wotm::sym::gUseUnifiedView) &&
                               hud >= kGame && hud < kGame + 4u * kHudStride ? rd32(rdram, hud) : ~0u;
    if (v >= uint32_t(views))
    {
        g_bossBar.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t cam0 = kCameras + kCamCs, camCs = rd32(rdram, kCameras + kCamStride * v + kCamCs) & 0x1FFFFFFFu, saved = rd32(rdram, cam0);
    if (camCs)
        wr32(rdram, cam0, camCs);
    g_bossBar.orig(rdram, ctx, runtime);
    wr32(rdram, cam0, saved);
    auto valid = [](uint32_t cs) { return cs >= 0x1000u && cs < 0x2000000u; };
    const uint32_t own = rd32(rdram, hud + kHudBossCs) & 0x1FFFFFFFu;
    uint32_t bar = 0;
    for (uint32_t j = 0; j < 4 && !bar; ++j)
        if (const uint32_t cs = rd32(rdram, kGame + kHudStride * j + kHudBossCs) & 0x1FFFFFFFu; valid(cs) && rd32(rdram, cs))
            bar = cs;
    if (!valid(own) || !bar || !camCs)
        return;
    for (uint32_t k = 0; k < 3; ++k)
    {
        const float eye = rdF(rdram, camCs + 0x10 + 4 * k);
        wrF(rdram, bar + 0x10 + 4 * k, eye + 2.f * (rdF(rdram, own + 0x10 + 4 * k) - eye));
    }
    if (bar != own)
    {
        wotm::guestmem::copy(rdram, bar + 0x20, rdram + own + 0x20, 0x40);   // mat
        wotm::guestmem::put<uint8_t>(rdram, bar + 0xC, rdram[own + 0xC]);                          // drawMe
        wotm::guestmem::put<uint8_t>(rdram, own + 0xC, 0);
    }
}

// Guard for hdReparentCsGrid(cs, pos, radius): it removes the cs from the cells of the old box (cs +0x98..+0xA4: x0, y0, x1, y1) that are not
// in the new one, with a loop from x0 to x1. An old box with garbage or a NaN/infinite position hangs the game in that loop (stage 3 with 2 players, the
// EE stuck in hdReparentCsGrid). On entry: an absurd box becomes empty and an invalid position makes the call touch nothing; both
// produce a [coop] line with the caller (up to 16).
Hook g_reparent{fn::hdReparentCsGrid__FP3_csP8_fvectorf};
void reparentHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_reparent.addr)
    {
        static int s_logs = 0;
        const uint32_t cs = GPR_U32(ctx, 4) & 0x1FFFFFFFu, pos = GPR_U32(ctx, 5) & 0x1FFFFFFFu, ra = GPR_U32(ctx, 31);
        const float p[3] = {rdF(rdram, pos), rdF(rdram, pos + 4), rdF(rdram, pos + 8)};
        const int32_t b[4] = {int32_t(rd32(rdram, cs + 0x98)), int32_t(rd32(rdram, cs + 0x9C)), int32_t(rd32(rdram, cs + 0xA0)), int32_t(rd32(rdram, cs + 0xA4))};
        const bool badPos = !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || std::fabs(p[0]) > 1e6f || std::fabs(p[1]) > 1e6f;
        const bool badBox = b[2] - int64_t(b[0]) > 256 || b[3] - int64_t(b[1]) > 256 || b[0] < -256 || b[1] < -256;
        if ((badPos || badBox) && s_logs++ < 16)
            std::fprintf(stderr, "[coop] grid: cs %x (ra %x) pos %g %g %g box %d %d %d %d%s\n", cs, ra, double(p[0]), double(p[1]), double(p[2]), b[0], b[1],
                         b[2], b[3], badPos ? ": invalid position, ignored" : ": box rebuilt");
        if (badPos)
        {
            ctx->pc = ra;
            return;
        }
        if (badBox)
        {
            wr32(rdram, cs + 0x98, 1u); wr32(rdram, cs + 0x9C, 1u); wr32(rdram, cs + 0xA0, 0u); wr32(rdram, cs + 0xA4, 0u);
        }
    }
    g_reparent.orig(rdram, ctx, runtime);
}

// LevelPickups::update (0x181EC0), done here with the same steps. The retail loops walk the list with next saved before the
// pick-up's update (inUse and inFlight) or read after it (active): if one's update removes another node (or its own) from the list (pick up,
// drop, throw, kill), the loop continues along the other list and never gets back to the head. With more than one player holding and throwing
// this happened in stage 3 (the EE stuck in RigidPickup::updateActive). Here each list is snapshotted beforehand and each node only runs if it is
// still in it on its turn. A [coop] line when a node left the list in the middle of the pass (up to 16).
constexpr uint32_t kPkActive = wotm::sym::x_12LevelPickups_s_activeList, kPkInUse = wotm::sym::x_12LevelPickups_s_inUseList,
                   kPkInFlight = wotm::sym::x_12LevelPickups_s_inFlightList, kPkRegen = wotm::sym::x_12LevelPickups_s_regenList;
Hook g_pickups{fn::update__12LevelPickups};
int snapList(uint8_t *rdram, uint32_t head, uint32_t *out, int max)
{
    int k = 0;
    for (uint32_t n = rd32(rdram, head + 4) & 0x1FFFFFFFu; n && n != head && k < max; n = rd32(rdram, n + 4) & 0x1FFFFFFFu)
        out[k++] = n;
    return k;
}
bool inList(uint8_t *rdram, uint32_t head, uint32_t node)
{
    int k = 0;
    for (uint32_t n = rd32(rdram, head + 4) & 0x1FFFFFFFu; n && n != head && k < 512; n = rd32(rdram, n + 4) & 0x1FFFFFFFu, ++k)
        if (n == node)
            return true;
    return false;
}
uint32_t callVirtual(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t obj, uint32_t slot)
{
    const uint32_t vt = rd32(rdram, obj + 0x10) & 0x1FFFFFFFu;
    const int16_t adj = int16_t(rd32(rdram, vt + slot - 4) & 0xFFFFu);
    return call(rdram, ctx, runtime, rd32(rdram, vt + slot), {obj + uint32_t(int32_t(adj))});
}
void pickupsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc != g_pickups.addr)
    {
        g_pickups.orig(rdram, ctx, runtime);
        return;
    }
    static int s_logs = 0;
    auto gone = [&](const char *list, uint32_t n) {
        if (s_logs++ < 16)
            std::fprintf(stderr, "[coop] pick-ups: node %x left list %s in the middle of the pass\n", n, list);
    };
    uint32_t nodes[256];
    wr32(rdram, wotm::sym::x_12LevelPickups_s_militaryStillAlive, 0u);
    int k = snapList(rdram, kPkActive, nodes, 256);
    for (int i = 0; i < k; ++i)
    {
        if (!inList(rdram, kPkActive, nodes[i]))
        {
            gone("active", nodes[i]);
            continue;
        }
        if (!callVirtual(rdram, ctx, runtime, rd32(rdram, nodes[i]) & 0x1FFFFFFFu, 0x64))
            call(rdram, ctx, runtime, fn::killPickup__12LevelPickupsGQ2t10LinkedList1ZP6Pickup8Iteratori, {nodes[i], 1u});
    }
    for (const uint32_t head : {kPkInUse, kPkInFlight})
    {
        k = snapList(rdram, head, nodes, 256);
        for (int i = 0; i < k; ++i)
        {
            if (!inList(rdram, head, nodes[i]))
            {
                gone(head == kPkInUse ? "inUse" : "inFlight", nodes[i]);
                continue;
            }
            uint32_t p = rd32(rdram, nodes[i]) & 0x1FFFFFFFu;
            if (rdram[p + 0x50] & 4u)
                callVirtual(rdram, ctx, runtime, p, 0x64);
            p = rd32(rdram, nodes[i]) & 0x1FFFFFFFu;
            if (head == kPkInUse || rd32(rdram, p + 0xA0) != 27u)
                call(rdram, ctx, runtime, fn::updatePickupSound__11PickupSound, {p + 0x100u});
        }
    }
    k = snapList(rdram, kPkRegen, nodes, 256);
    for (int i = 0; i < k; ++i)
    {
        const uint32_t n = nodes[i];
        if (!inList(rdram, kPkRegen, n) || !call(rdram, ctx, runtime, fn::regenUpdate__6Pickup, {rd32(rdram, n)}))
            continue;
        const uint32_t next = rd32(rdram, n + 4), prev = rd32(rdram, n + 8);
        if (prev)
            wr32(rdram, (prev & 0x1FFFFFFFu) + 4, next);
        if (next)
            wr32(rdram, (next & 0x1FFFFFFFu) + 8, prev);
        wr32(rdram, n + 8, kPkActive);
        wr32(rdram, n + 4, rd32(rdram, kPkActive + 4));
        wr32(rdram, kPkActive + 4, n);
        if (const uint32_t nn = rd32(rdram, n + 4))
            wr32(rdram, (nn & 0x1FFFFFFFu) + 8, n);
        callVirtual(rdram, ctx, runtime, rd32(rdram, n) & 0x1FFFFFFFu, 0x3C);
    }
    ctx->pc = GPR_U32(ctx, 31);
}

// Goliath Prime (stage 3): the boss script (Ai::updateAssBoss and the patterns it calls), the spin (StateTopSpin::update and
// acceptHit) and the missiles (StateCannonHands::update) aim at game->m_monsters[0], and Monster::takeHit of 0x1A0 only accepts a normal hit
// coming from it (attackerId == m_monsters[0]->m_id). Target drawn at random among the living players, again on each Ai::setAssBossState of the
// boss (each attack) and when the target dies or leaves; during those calls m_monsters[0] is the target. In the boss's takeHit, a hit from
// any player counts (the m_id of m_monsters[0] is the attacker's during the call). A [coop] Goliath line when the target changes.
constexpr uint32_t kId = 0x20, kStateOwner = 0xC;
Hook g_assBoss{fn::updateAssBoss__2Ai}, g_spinUpd{fn::update__12StateTopSpin}, g_spinHit{fn::acceptHit__12StateTopSpinR8HitEvent},
    g_cannon{fn::update__16StateCannonHands}, g_bossState{fn::setAssBossState__2Aii}, g_bossHit{fn::takeHit__7MonsterP8_fvectorfi};
int g_bossTarget = -1;
bool bossCoop(uint8_t *rdram, uint32_t owner)
{
    const uint32_t boss = rd32(rdram, wotm::sym::assBoss) & 0x1FFFFFFFu;
    return boss && (owner & 0x1FFFFFFFu) == boss && rd32(rdram, kGameMode) == 1u && players(rdram) > 1;
}
bool alive(uint8_t *rdram, int i)
{
    const uint32_t p = monster(rdram, i);
    return p && !g_out[i] && !rd8(rdram, p + kDead) && rdF(rdram, p + kHealth) > 0.f;
}
void rerollBossTarget(uint8_t *rdram)
{
    static uint32_t s_seed = 0x9E3779B9u;
    int live[4], k = 0;
    for (int i = 0, n = std::min(players(rdram), 4); i < n; ++i)
        if (alive(rdram, i))
            live[k++] = i;
    if (!k)
        return;
    s_seed ^= s_seed << 13, s_seed ^= s_seed >> 17, s_seed ^= s_seed << 5;
    const int t = live[s_seed % uint32_t(k)];
    static int s_logs = 0;
    if (t != g_bossTarget && s_logs++ < 64)
        std::fprintf(stderr, "[coop] Goliath: target player %d\n", t + 1);
    g_bossTarget = t;
}
uint32_t bossTarget(uint8_t *rdram)
{
    if (g_bossTarget < 0 || g_bossTarget >= players(rdram) || !alive(rdram, g_bossTarget))
        rerollBossTarget(rdram);
    return g_bossTarget >= 0 ? monster(rdram, g_bossTarget) : 0u;
}
void withBossTarget(Hook &h, uint32_t owner, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t t = ctx->pc == h.addr && bossCoop(rdram, owner) ? bossTarget(rdram) : 0u, p1 = rd32(rdram, kMonsters);
    if (t && t != (p1 & 0x1FFFFFFFu))
        wr32(rdram, kMonsters, t);
    h.orig(rdram, ctx, runtime);
    if (t)
        wr32(rdram, kMonsters, p1);
}
void assBossHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    withBossTarget(g_assBoss, rd32(rdram, GPR_U32(ctx, 4) & 0x1FFFFFFFu), rdram, ctx, runtime);   // Ai::monster (+0)
}
void spinUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    withBossTarget(g_spinUpd, rd32(rdram, (GPR_U32(ctx, 4) & 0x1FFFFFFFu) + kStateOwner), rdram, ctx, runtime);
}
void spinHitHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    withBossTarget(g_spinHit, rd32(rdram, (GPR_U32(ctx, 4) & 0x1FFFFFFFu) + kStateOwner), rdram, ctx, runtime);
}
void cannonHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    withBossTarget(g_cannon, rd32(rdram, (GPR_U32(ctx, 4) & 0x1FFFFFFFu) + kStateOwner), rdram, ctx, runtime);
}
void bossStateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const bool on = ctx->pc == g_bossState.addr && bossCoop(rdram, rd32(rdram, GPR_U32(ctx, 4) & 0x1FFFFFFFu));
    g_bossState.orig(rdram, ctx, runtime);
    if (on)
        rerollBossTarget(rdram);
}
void bossHitHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    uint32_t p1 = 0, oldId = 0;
    if (ctx->pc == g_bossHit.addr && bossCoop(rdram, GPR_U32(ctx, 4)))
    {
        const uint32_t attacker = GPR_U32(ctx, 6);
        for (int i = 0, n = std::min(players(rdram), 4); i < n && !p1; ++i)
            if (const uint32_t p = monster(rdram, i); p && rd32(rdram, p + kId) == attacker)
                p1 = rd32(rdram, kMonsters) & 0x1FFFFFFFu;
        if (p1)
        {
            oldId = rd32(rdram, p1 + kId);
            wr32(rdram, p1 + kId, attacker);
        }
    }
    g_bossHit.orig(rdram, ctx, runtime);
    if (p1)
        wr32(rdram, p1 + kId, oldId);
}

// Plant (3-Mile, stage 6): PlantBoss::update and the pieces it calls (heads, roots, base) aim at game->m_monsters[0], and with
// P1 dead or out the attack cycle goes back to the start every frame (the plant stops). During the update, m_monsters[0] is the target:
// drawn at random among the living players at each step of the cycle (m_14, m_18) and when the target dies or leaves, never while a head is holding
// someone. Roots: each one spawns around a randomly drawn player and follows that player; on the strike (state 3) it hurts anyone near
// the tip (the same call, once per nearby player). Base: the slap (states 8 and 9) catches whoever hit it. Bite:
// InitPlantBossCamera uses camera 0; with the bitten player in another view, camera 0 and theirs swap places during the call, and the
// return of POV 3 (0 or 5, as retail does on camera 0) is done here when the head lets them go. Opening and ending (m_08 > 0): no swap,
// and retail's cleanUpForMovie on P1 applies to everyone. A [coop] plant line.
constexpr uint32_t kPlant = wotm::sym::plantBoss, kPlantHeads = kPlant + 0x20, kHeadStride = 0x250, kPlantRoots = kPlant + 0x710,
                   kRootStride = 0xE0, kPlantBase = kPlant + 0xFD0;
Hook g_plantUpd{fn::update__9PlantBoss}, g_plantCam{fn::InitPlantBossCamera__7Cameras}, g_rootWake{fn::wakeUp__13PlantBossRooti},
    g_rootUpd{fn::update__13PlantBossRoot}, g_baseHit{fn::takeHit__13PlantBossBaseP8_fvectorfi}, g_baseUpd{fn::update__13PlantBossBase};
bool g_inPlant = false;
uint32_t g_plantP[4] = {};   // the players during the update (m_monsters[0] is swapped)
int g_plantN = 0, g_plantTarget = -1, g_rootOwner[10] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1}, g_smackee = -1, g_chompView = -1;
uint32_t g_chompMon = 0, g_plantCycle = ~0u;

uint32_t plantPlayer(uint8_t *rdram, int i) { return g_inPlant ? g_plantP[i] : monster(rdram, i); }
bool plantAlive(uint8_t *rdram, int i)
{
    const uint32_t p = i >= 0 && i < g_plantN ? g_plantP[i] : 0u;
    return p && !g_out[i] && !rd8(rdram, p + kDead) && rdF(rdram, p + kHealth) > 0.f;
}
int plantPick(uint8_t *rdram)
{
    static uint32_t s = 0x2545F491u;
    int live[4], k = 0;
    for (int i = 0; i < g_plantN; ++i)
        if (plantAlive(rdram, i))
            live[k++] = i;
    if (!k)
        return -1;
    s ^= s << 13, s ^= s >> 17, s ^= s << 5;
    return live[s % uint32_t(k)];
}
// Any head with a player in its mouth (bit them and has not spat them out yet)
bool plantHolding(uint8_t *rdram)
{
    for (uint32_t h = 0; h < 3; ++h)
    {
        const uint32_t p = kPlantHeads + kHeadStride * h, st = rd32(rdram, p + 0x18);
        if (rd32(rdram, p + 0x14) && rd32(rdram, p + 0x28) && ((st >= 2u && st <= 7u) || (st == 8u && rd32(rdram, p + 0x24) == 0u)))
            return true;
    }
    return false;
}
void swapCameras(uint8_t *rdram, uint32_t v)
{
    static uint8_t tmp[wotm_split4::kCamStride];
    const uint32_t a = wotm_split4::camera(0), b = wotm_split4::camera(int(v));
    std::memcpy(tmp, rdram + a, sizeof tmp);
    wotm::guestmem::copy(rdram, a, rdram + b, sizeof tmp);
    wotm::guestmem::copy(rdram, b, tmp, sizeof tmp);
}

// Diagnostics (WOTM_PLANTLOG=1): every hit that reaches a head (and why it ignores it) and, every 2 s, the plant's state.
// WOTM_PLANTKILL=<1 to 3>: the first N heads die on their own, each time one bites (P1 does not need to hit), to reach phase 2 or 3
Hook g_headHit{fn::takeHit__13PlantBossHeadP8_fvectorfi};
void plantDiag(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    static const bool log = std::getenv("WOTM_PLANTLOG") != nullptr;
    static const int phase = [] { const char *e = std::getenv("WOTM_PLANTKILL"); return e ? std::clamp(std::atoi(e), 0, 3) : 0; }();
    static uint32_t n = 0;
    const int32_t dead = static_cast<int32_t>(rd32(rdram, wotm::sym::numDeadHeads));
    if (dead < phase && dead >= 0)
    {
        // the current head, when exposed (states 2 to 4: biting), takes a 1000 hit from P1 through the game's takeHit
        // the attacker is the first living player (with P1 dead, P2)
        uint32_t p1 = 0;
        for (int i = 0; i < 4 && !p1; ++i)
            if (alive(rdram, i))
                p1 = monster(rdram, i);
        const uint32_t h = kPlantHeads + kHeadStride * uint32_t(dead), st = rd32(rdram, h + 0x18);
        if (st >= 2u && st <= 4u && p1)
        {
            const float f12 = ctx->f[12];
            ctx->f[12] = 1000.f;
            call(rdram, ctx, runtime, fn::takeHit__13PlantBossHeadP8_fvectorfi, {h, wotm_modes4::kScratch, rd32(rdram, p1 + kId)});
            ctx->f[12] = f12;
            std::fprintf(stderr, "[coop] plant: test, head %d knocked down\n", dead);
        }
    }
    // WOTM_PLANTKILLHELD=1: the player a head is holding dies (once), as when the slap or the bite knocks them down while held
    static const bool killHeld = std::getenv("WOTM_PLANTKILLHELD") != nullptr;
    static bool killed = false;
    if (killHeld && !killed && plantHolding(rdram) && plantAlive(rdram, g_plantTarget))
    {
        killed = true;
        const float f12 = ctx->f[12];
        ctx->f[12] = 1000.f;
        call(rdram, ctx, runtime, fn::takeDamage__7MonsterfbP7Monster, {g_plantP[g_plantTarget], 1u, 0u});
        ctx->f[12] = f12;
        std::fprintf(stderr, "[coop] plant: test, player %d died stuck in the mouth of a head\n", g_plantTarget + 1);
    }
    if (log && (n++ % 120u) == 0u)
    {
        std::fprintf(stderr, "[plantlog] m_04 %d m_08 %d m_0C %u m_10 %u cycle %u/%u base %u dead %d target %d |", static_cast<int32_t>(rd32(rdram, kPlant + 4)),
                     static_cast<int32_t>(rd32(rdram, kPlant + 8)), rd32(rdram, kPlant + 0xC), rd32(rdram, kPlant + 0x10),
                     rd32(rdram, kPlant + 0x14), rd32(rdram, kPlant + 0x18), rd32(rdram, kPlantBase + 0x14),
                     static_cast<int32_t>(rd32(rdram, wotm::sym::numDeadHeads)), g_plantTarget);
        for (uint32_t h = 0; h < 3; ++h)
        {
            const uint32_t p = kPlantHeads + kHeadStride * h;
            std::fprintf(stderr, " head%u: state %u awake %u holding %u flags %x health %.1f |", h, rd32(rdram, p + 0x18), rd32(rdram, p + 0x14),
                         rd32(rdram, p + 0x28), rd32(rdram, p + 4) & 0xFFFFu, rdF(rdram, p + 0x1C));
            if (const uint32_t cs = p + 0x190)
                std::fprintf(stderr, " pos %.0f,%.0f,%.0f |", rdF(rdram, cs + 0x10), rdF(rdram, cs + 0x14), rdF(rdram, cs + 0x18));
        }
        for (int i = 0; i < 2; ++i)
            if (const uint32_t m = monster(rdram, i); m && (rd32(rdram, m + kCs) & 0x1FFFFFFFu))
            {
                const uint32_t cs = rd32(rdram, m + kCs) & 0x1FFFFFFFu;
                std::fprintf(stderr, " J%d %.0f,%.0f,%.0f id %u %s |", i + 1, rdF(rdram, cs + 0x10), rdF(rdram, cs + 0x14), rdF(rdram, cs + 0x18),
                             rd32(rdram, m + kId), alive(rdram, i) ? "alive" : "dead");
            }
        std::fprintf(stderr, "\n");
    }
}
void headHitHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    static const bool log = std::getenv("WOTM_PLANTLOG") != nullptr;
    const uint32_t self = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
    static int logged = 0;
    if (log && logged < 300 && ctx->pc == g_headHit.addr && self >= kPlantHeads && self < kPlantHeads + 3 * kHeadStride)
    {
        ++logged;
        const uint32_t h = (self - kPlantHeads) / kHeadStride;
        const float before = rdF(rdram, self + 0x1C);
        const float dmg = ctx->f[12];
        const uint32_t attacker = GPR_U32(ctx, 6);
        g_headHit.orig(rdram, ctx, runtime);
        constexpr uint32_t kInfo = wotm::sym::x_8HitEvent_s_takeHitInfo;
        std::fprintf(stderr, "[plantlog] hit on head %u: damage %.2f attacker %u type %u source %u state %u holding %u health %.1f -> %.1f\n", h, dmg,
                     attacker, rd32(rdram, kInfo + 0xC), rd32(rdram, kInfo + 0x10), rd32(rdram, self + 0x18), rd32(rdram, self + 0x28), before, rdF(rdram, self + 0x1C));
        return;
    }
    g_headHit.orig(rdram, ctx, runtime);
}

void plantUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_plantUpd.addr && !g_inPlant && rd32(rdram, kGameMode) == 1u && rd32(rdram, kPlant) ? players(rdram) : 0;
    if (n < 2)
    {
        g_plantUpd.orig(rdram, ctx, runtime);
        plantDiag(rdram, ctx, runtime);
        return;
    }
    g_plantN = n;
    for (int i = 0; i < 4; ++i)
        g_plantP[i] = i < n ? monster(rdram, i) : 0u;
    const int32_t m08 = static_cast<int32_t>(rd32(rdram, kPlant + 0x08));
    const bool movie = m08 > 0 && (rd32(rdram, kPlant + 0x0C) == 0u || static_cast<int32_t>(rd32(rdram, wotm::sym::numDeadHeads)) >= 2);
    const uint32_t cycle = rd32(rdram, kPlant + 0x14) * 64u + rd32(rdram, kPlant + 0x18);
    if (!plantHolding(rdram) && (cycle != g_plantCycle || !plantAlive(rdram, g_plantTarget)))
    {
        const int t = plantPick(rdram);
        static int s_logs = 0;
        if (t >= 0 && t != g_plantTarget && s_logs++ < 64)
            std::fprintf(stderr, "[coop] plant: target player %d\n", t + 1);
        if (t >= 0)
            g_plantTarget = t;
        g_plantCycle = cycle;
    }
    const uint32_t p1 = rd32(rdram, kMonsters), t = !movie && g_plantTarget >= 0 && g_plantTarget < n ? g_plantP[g_plantTarget] : 0u;
    if (t)
        wr32(rdram, kMonsters, t);
    g_inPlant = true;
    g_plantUpd.orig(rdram, ctx, runtime);
    g_inPlant = false;
    wr32(rdram, kMonsters, p1);
    plantDiag(rdram, ctx, runtime);
    if (movie)
        for (int i = 1; i < n; ++i)
            if (g_plantP[i] && !g_out[i])
                call(rdram, ctx, runtime, fn::cleanUpForMovie__7Monster, {g_plantP[i]});
    if (g_chompView > 0 && !plantHolding(rdram))
    {
        const uint32_t cam = wotm_split4::camera(g_chompView);
        if (rd32(rdram, cam + wotm_split4::kCamPov) == 3u)
        {
            const uint32_t st = rd32(rdram, g_chompMon + kState) & 0x1FFFFFFFu;
            const uint32_t pov = st >= 0x1000u && (rd32(rdram, st + 4) & 0x10u) ? 5u : 0u;
            call(rdram, ctx, runtime, fn::SetCameraPOV__7CamerasiQ26Camera9CameraPOV, {uint32_t(g_chompView), pov});
            wr32(rdram, cam + 0xD9C, 1u);
        }
        g_chompView = -1;
    }
}

void plantCamHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t m = rd32(rdram, kMonsters) & 0x1FFFFFFFu;
    const uint32_t v = ctx->pc == g_plantCam.addr && g_inPlant && m ? rd32(rdram, m + kCameraView) : 0u;
    if (v == 0u || v > 3u || v >= rd32(rdram, wotm_split4::kNumCameras))
    {
        g_plantCam.orig(rdram, ctx, runtime);
        return;
    }
    swapCameras(rdram, v);
    g_plantCam.orig(rdram, ctx, runtime);
    swapCameras(rdram, v);
    g_chompView = int(v);
    g_chompMon = m;
    std::fprintf(stderr, "[coop] plant: bite on camera %u\n", v);
}

void rootWakeHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t idx = GPR_U32(ctx, 5);
    const int o = ctx->pc == g_rootWake.addr && g_inPlant && idx < 10u ? plantPick(rdram) : -1;
    if (idx < 10u)
        g_rootOwner[idx] = o;
    const uint32_t cur = rd32(rdram, kMonsters);
    if (o >= 0)
        wr32(rdram, kMonsters, g_plantP[o]);
    g_rootWake.orig(rdram, ctx, runtime);
    if (o >= 0)
        wr32(rdram, kMonsters, cur);
}

void rootUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t self = GPR_U32(ctx, 4) & 0x1FFFFFFFu;
    if (ctx->pc != g_rootUpd.addr || !g_inPlant || self < kPlantRoots || self >= kPlantRoots + 10u * kRootStride)
    {
        g_rootUpd.orig(rdram, ctx, runtime);
        return;
    }
    const int o = g_rootOwner[(self - kPlantRoots) / kRootStride];
    const uint32_t cur = rd32(rdram, kMonsters), owner = plantAlive(rdram, o) ? g_plantP[o] : (cur & 0x1FFFFFFFu);
    const R5900Context saved = *ctx;
    wr32(rdram, kMonsters, owner);
    g_rootUpd.orig(rdram, ctx, runtime);
    for (int j = 0; j < g_plantN; ++j)
    {
        const uint32_t p = g_plantP[j];
        if (p == owner || !plantAlive(rdram, j) || rd32(rdram, self + 0x14) != 3u)
            continue;
        const uint32_t cs = rd32(rdram, p + kCs) & 0x1FFFFFFFu;
        const float dx = rdF(rdram, self + 0x80) - rdF(rdram, cs + 0x10), dy = rdF(rdram, self + 0x84) - rdF(rdram, cs + 0x14),
                    dz = rdF(rdram, self + 0x88) - rdF(rdram, cs + 0x18);
        if (dx * dx + dy * dy + dz * dz >= 100.f * 100.f)   // the call checks the retail 75
            continue;
        wr32(rdram, kMonsters, p);
        R5900Context c = saved;
        g_rootUpd.orig(rdram, &c, runtime);
    }
    wr32(rdram, kMonsters, cur);
}

void baseHitHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const bool on = ctx->pc == g_baseHit.addr && (GPR_U32(ctx, 4) & 0x1FFFFFFFu) == kPlantBase;
    const uint32_t attacker = GPR_U32(ctx, 6), before = rd32(rdram, kPlantBase + 0x14);
    // the body of a dead player rests against the base and hits it every frame (contact hit): the leaf kept slapping nonstop, and the
    // slap threw the body back. A hit from a dead or out player does not count (in retail a dead P1 means the fight is over)
    if (on)
        for (int i = 0, n = players(rdram); i < n; ++i)
            if (const uint32_t p = plantPlayer(rdram, i); p && rd32(rdram, p + kId) == attacker && !plantAlive(rdram, i))
                return;
    g_baseHit.orig(rdram, ctx, runtime);
    const uint32_t after = rd32(rdram, kPlantBase + 0x14);
    static const bool log = std::getenv("WOTM_PLANTLOG") != nullptr;
    static int logged = 0;
    if (log && on && logged < 400)
    {
        ++logged;
        int who = -1;
        for (int i = 0, n = players(rdram); i < n; ++i)
            if (const uint32_t p = plantPlayer(rdram, i); p && rd32(rdram, p + kId) == attacker)
                who = i;
        constexpr uint32_t kInfo = wotm::sym::x_8HitEvent_s_takeHitInfo;
        std::fprintf(stderr, "[plantlog] hit on base: attacker %u (player %d, alive %d) type %u source %u state %u -> %u\n", attacker, who + 1,
                     who >= 0 && plantAlive(rdram, who) ? 1 : 0, rd32(rdram, kInfo + 0xC), rd32(rdram, kInfo + 0x10), before, after);
    }
    if (!on || after == before || (after != 8u && after != 9u))
        return;
    g_smackee = -1;
    for (int i = 0, n = players(rdram); i < n; ++i)
        if (const uint32_t p = plantPlayer(rdram, i); p && rd32(rdram, p + kId) == attacker)
            g_smackee = i;
}

void baseUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t st = rd32(rdram, kPlantBase + 0x14);
    const bool on = ctx->pc == g_baseUpd.addr && g_inPlant && (st == 8u || st == 9u) && g_smackee >= 0 && g_smackee < g_plantN &&
                    g_plantP[g_smackee];
    const uint32_t cur = rd32(rdram, kMonsters);
    if (on)
        wr32(rdram, kMonsters, g_plantP[g_smackee]);
    g_baseUpd.orig(rdram, ctx, runtime);
    if (on)
        wr32(rdram, kMonsters, cur);
}

// LevelPickups::enableHighlights(v): the green pick-up is that of m_monsters[v] (and it clears that of m_monsters[o], the other split-screen
// player). During the call m_monsters[v] is the player of view v; with 1 view, m_numMonsters is 1 (nothing from the other player).
Hook g_highlights{fn::enableHighlights__12LevelPickupsi};
void highlightsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_highlights.addr && g_views ? viewPlayers(rdram) : 0;
    if (!n)
    {
        g_highlights.orig(rdram, ctx, runtime);
        return;
    }
    hudRestore(rdram);
    const uint32_t ra = GPR_U32(ctx, 31), num = rd32(rdram, kNumMonsters);
    uint32_t saved[4];
    for (uint32_t i = 0; i < 4; ++i)
        saved[i] = rd32(rdram, kMonsters + 4u * i);
    for (int v = 0; v < g_views; ++v)
        wr32(rdram, kMonsters + 4u * uint32_t(v), saved[g_map[v]]);
    if (g_views == 1)
        wr32(rdram, kNumMonsters, 1u);
    g_highlights.orig(rdram, ctx, runtime);
    if (ctx->pc != ra)
        std::fprintf(stderr, "[coop] enableHighlights paused midway\n");
    for (uint32_t i = 0; i < 4; ++i)
        wr32(rdram, kMonsters + 4u * i, saved[i]);
    wr32(rdram, kNumMonsters, num);
}

void okToUnifyHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    hudRestore(rdram);
    if (ctx->pc == g_okToUnify.addr && g_initAfter.on)
    {
        g_initAfter.on = false;
        initPlayersAfter(rdram, ctx, runtime, g_initAfter.was, g_initAfter.remapped);
    }
    if (ctx->pc == g_okToUnify.addr)
        dbgTick(rdram);
    // View 0 goes back to camera 0 (outside the unified view). With everyone dead the game joins the screen (view 0 borrows the _cs of 2), and
    // a viewCreate of view 0 in the meantime (the retry load) writes ownCs = the borrowed cs: on leaving the unified view,
    // viewGrappleConfig gave view 0 back to camera 2 (stopped, POV 3) and P1 vanished from its half. The PLAY AGAIN of last monster
    // standing (m_mode 2 and 3, 2 to 4 players) takes the same path; there the screen really does join with the two close together (the borrowed cs
    // with the right ownCs), so only the wrong ownCs matters
    const bool lmsSplit = !players(rdram) && wotm_lms::on() && static_cast<int32_t>(rd32(rdram, kNumPlayers)) > 1;
    if (ctx->pc == g_okToUnify.addr && (players(rdram) > 1 || lmsSplit) && !rd32(rdram, wotm::sym::gUseUnifiedView) &&
        !rd32(rdram, wotm::sym::moviePlaying))
    {
        const uint32_t vi = wotm::sym::viewInfo, cs0 = rd32(rdram, wotm_split4::camera(0) + wotm_split4::kCamCs);
        if (cs0 && (rd32(rdram, vi + 0x10) != cs0 || (!lmsSplit && rd32(rdram, vi) != cs0)))
        {
            std::fprintf(stderr, "[coop] view 0: camera %x (own %x) -> %x, that of camera 0\n", rd32(rdram, vi), rd32(rdram, vi + 0x10), cs0);
            wr32(rdram, vi + 0x10, cs0);
            wr32(rdram, vi, cs0);
        }
    }
    const int n = ctx->pc == g_okToUnify.addr ? players(rdram) : 0;
    if (n != 2)
    {
        const uint32_t ra = GPR_U32(ctx, 31);
        g_okToUnify.orig(rdram, ctx, runtime);
        if ((n || viewPlayers(rdram)) && ctx->pc == ra)   // the arcade (m_mode 2 and 3) also rebuilds the screen when someone leaves
            applyLayout(rdram, ctx, runtime);
        return;
    }
    const uint32_t slots = std::min<uint32_t>(rd32(rdram, kNumSlots), wotm_split4::slotCap());
    for (uint32_t i = 0; i < slots; ++i)
        wr32(rdram, wotm_split4::slotAt(i) + kCamUnify, 0u);
    applyLayout(rdram, ctx, runtime);
    ctx->pc = GPR_U32(ctx, 31);
}

// Capitol (stage 11, Cerebulon): FinalBoss::updateMecha writes m_monster7C = m_monsters[0] in state 1 and aims only at it (tower,
// laser, step in y); updateJelly and the jelly's StateUltraTazer::update (m_monster74) chase and shock m_monster7C /
// m_monsters[0]. The target is drawn among the living players on entering the step (Mecha: state 2, coming from 1 or 8; jelly: state 1,
// coming from the puddle) and when the target dies or leaves (except during the Mecha's shot and the jelly's shock, which the game itself ends with the target
// dead). During the boss update and the jelly shock, m_monsters[0] and m_monster7C hold the target; in the cinematics (Mecha 0 and 9, jelly
// 5, phase 3) there is no swap and the retail cleanUpForMovie applies to everyone. One [coop] Cerebulon line per draw.
constexpr uint32_t kFinal = wotm::sym::finalBoss, kFinalActive = kFinal + 0x18, kFinalPhase = kFinal + 0x1C, kFinalState = kFinal + 0x20,
                   kFinalTimer = kFinal + 0x28, kFinalJelly = kFinal + 0x74, kFinalTarget = kFinal + 0x7C;
Hook g_finalUpd{fn::update__9FinalBoss}, g_tazerUpd{fn::update__15StateUltraTazer};
int g_finalTarget = -1;
uint32_t g_finalStep = ~0u;   // phase * 16 + state on entering the previous update

bool finalCoop(uint8_t *rdram)
{
    return rd32(rdram, kGameMode) == 1u && rd32(rdram, kFinalActive) && players(rdram) > 1;
}
// Boss cinematic: retail calls cleanUpForMovie on P1 (on m_monster7C in phase 3)
bool finalMovie(uint8_t *rdram)
{
    const uint32_t ph = rd32(rdram, kFinalPhase), st = rd32(rdram, kFinalState);
    return ph >= 3u || (ph == 0u && (st == 9u || (st == 0u && static_cast<int32_t>(rd32(rdram, kFinalTimer)) > 0))) || (ph == 1u && st == 5u);
}
void finalReroll(uint8_t *rdram, const char *why)
{
    static uint32_t s = 0x6C8E9CF5u;
    int live[4], k = 0;
    for (int i = 0, n = std::min(players(rdram), 4); i < n; ++i)
        if (alive(rdram, i))
            live[k++] = i;
    if (!k)
        return;
    s ^= s << 13, s ^= s >> 17, s ^= s << 5;
    const int t = live[s % uint32_t(k)];
    static int s_logs = 0;
    if (s_logs++ < 64)
        std::fprintf(stderr, "[coop] Cerebulon: target player %d (%s, phase %u state %u)\n", t + 1, why, rd32(rdram, kFinalPhase),
                     rd32(rdram, kFinalState));
    g_finalTarget = t;
}

void finalUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t ra = GPR_U32(ctx, 31);
    if (ctx->pc != g_finalUpd.addr || !finalCoop(rdram))
    {
        g_finalUpd.orig(rdram, ctx, runtime);
        return;
    }
    const int n = players(rdram);
    const uint32_t ph = rd32(rdram, kFinalPhase), st = rd32(rdram, kFinalState), step = ph * 16u + st;
    const bool movie = finalMovie(rdram);
    if (!movie && ph <= 1u)
    {
        const bool busy = (ph == 0u && st == 4u) || (ph == 1u && st == 2u);   // shot / shock: the game ends it with the target dead
        if (g_finalTarget < 0 || g_finalTarget >= n)
            finalReroll(rdram, "start");
        else if (step != g_finalStep && ((ph == 0u && st == 2u) || (ph == 1u && st == 1u)))
            finalReroll(rdram, "cycle");
        else if (!busy && !alive(rdram, g_finalTarget))
            finalReroll(rdram, "target down");
    }
    const uint32_t p1 = rd32(rdram, kMonsters), t = !movie && ph <= 1u && g_finalTarget >= 0 ? monster(rdram, g_finalTarget) : 0u;
    if (t)
    {
        wr32(rdram, kMonsters, t);
        if (ph == 1u || st >= 2u)   // in state 1 the Mecha itself writes m_monsters[0]
            wr32(rdram, kFinalTarget, t);
    }
    g_finalUpd.orig(rdram, ctx, runtime);
    if (t)
        wotmFinishGuestCall(rdram, ctx, runtime, ra);   // the swap holds until the end, even with the update paused midway
    wr32(rdram, kMonsters, p1);
    g_finalStep = step;
    if (movie)
    {
        const uint32_t done = rd32(rdram, kFinalPhase) >= 3u ? rd32(rdram, kFinalTarget) & 0x1FFFFFFFu : p1 & 0x1FFFFFFFu;
        for (int i = 0; i < n; ++i)
            if (const uint32_t m = monster(rdram, i); m && m != done && !g_out[i])
                call(rdram, ctx, runtime, fn::cleanUpForMovie__7Monster, {m});
    }
}

// The boss jelly's shock (StateUltraTazer, owner = finalBoss.m_monster74) aims at m_monsters[0]: during it, m_monster7C
void tazerUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t ra = GPR_U32(ctx, 31), owner = rd32(rdram, (GPR_U32(ctx, 4) & 0x1FFFFFFFu) + kStateOwner) & 0x1FFFFFFFu;
    const uint32_t jelly = rd32(rdram, kFinalJelly) & 0x1FFFFFFFu, target = rd32(rdram, kFinalTarget) & 0x1FFFFFFFu;
    const bool on = ctx->pc == g_tazerUpd.addr && jelly && owner == jelly && target && finalCoop(rdram);
    const uint32_t p1 = rd32(rdram, kMonsters);
    if (on)
        wr32(rdram, kMonsters, target);
    g_tazerUpd.orig(rdram, ctx, runtime);
    if (on)
    {
        wotmFinishGuestCall(rdram, ctx, runtime, ra);
        wr32(rdram, kMonsters, p1);
    }
}

// Tokyo (stage 9): tokyoUpdate only ends the stage with both AIs out and m_monsters[0] out of the death state (+0xE8), and the ending cinematic
// (script 0x2266) abducts only it (frames 260 to 630 of the disc animation: it rises, spins, vanishes at 600). During the call
// m_monsters[0] holds the leader: the first living player, fixed once the ending starts. In the cinematic, the others who remain do the
// same rise the leader did in that frame (same z, spin, matrix) and vanish with it (the leader's cleanUpForMovie applies to everyone:
// cleanUpHook). [coop] Tokyo line.
constexpr uint32_t kTokyoEnd = 0x006F8CF4u;   // static of tokyoUpdate (unnamed in the ELF): the stage ending has begun
Hook g_tokyoUpd{fn::tokyoUpdate__Fv};
int g_tokyoLead = -1;

void tokyoUpdHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t ra = GPR_U32(ctx, 31);
    const int n = ctx->pc == g_tokyoUpd.addr && rd32(rdram, kGameMode) == 1u ? players(rdram) : 0;
    if (!n)
    {
        g_tokyoUpd.orig(rdram, ctx, runtime);
        return;
    }
    const bool ending = rd32(rdram, kTokyoEnd) != 0u;
    if (!ending || g_tokyoLead < 0 || g_tokyoLead >= n)
    {
        int lead = -1;
        for (int i = 0; i < n && lead < 0; ++i)
            if (alive(rdram, i))
                lead = i;
        if (lead != g_tokyoLead && lead >= 0)
            std::fprintf(stderr, "[coop] Tokyo: leader player %d\n", lead + 1);
        g_tokyoLead = lead;
    }
    const uint32_t p1 = rd32(rdram, kMonsters), lead = g_tokyoLead >= 0 ? monster(rdram, g_tokyoLead) : 0u;
    const uint32_t leadCs = lead ? rd32(rdram, lead + kCs) & 0x1FFFFFFFu : 0u;
    const float z0 = leadCs ? rdF(rdram, leadCs + 0x18) : 0.f, roll0 = leadCs ? rdF(rdram, leadCs + 0x68) : 0.f;
    const uint8_t draw0 = leadCs ? rd8(rdram, leadCs + 0xC) : 0u;
    if (lead)
        wr32(rdram, kMonsters, lead);
    g_tokyoUpd.orig(rdram, ctx, runtime);
    if (lead)
        wotmFinishGuestCall(rdram, ctx, runtime, ra);
    wr32(rdram, kMonsters, p1);
    if (!lead || !rd32(rdram, kTokyoEnd))
        return;
    if (!ending)
        std::fprintf(stderr, "[coop] Tokyo: stage ending with player %d\n", g_tokyoLead + 1);
    const bool rise = rdF(rdram, leadCs + 0x68) != roll0, hide = draw0 && !rd8(rdram, leadCs + 0xC);
    const float dz = rdF(rdram, leadCs + 0x18) - z0;
    for (int i = 0; i < n; ++i)
    {
        const uint32_t m = monster(rdram, i);
        if (!m || i == g_tokyoLead || g_out[i])
            continue;
        const uint32_t cs = rd32(rdram, m + kCs) & 0x1FFFFFFFu;
        if (cs >= 0x1000u && rise)   // the retail abduction step (tokyoUpdate, frames 260 to 630)
        {
            wrF(rdram, cs + 0x18, rdF(rdram, cs + 0x18) + dz);
            const uint32_t vt = rd32(rdram, m + 0x10) & 0x1FFFFFFFu;
            const int16_t adj = static_cast<int16_t>(rd32(rdram, vt + 0x20) & 0xFFFFu);
            if (const uint32_t r = call(rdram, ctx, runtime, rd32(rdram, vt + 0x24), {m + static_cast<uint32_t>(int32_t(adj))}) & 0x1FFFFFFFu)
                wr32(rdram, r + 8, 0u);
            wrF(rdram, cs + 0x68, rdF(rdram, cs + 0x68) + 0.01f);
            call(rdram, ctx, runtime, fn::mathfRotMatrixRPH__FPA3_fP8_fvector, {cs + 0x20, cs + 0x60});
            wr32(rdram, m + 0x18, 0u);
        }
        if (cs >= 0x1000u && hide)
            wotm_modes4::wr8(rdram, cs + 0xC, 0u);
    }
}

// Mecha laser rumble: after takeDamage on the target, updateMecha calls inputSetActuator(0, ...), always P1's controller;
// in that call (identified by the return address) it goes to the drawn target's controller (inputGetPlayerPad). [coop] Cerebulon: rumble line.
constexpr uint32_t kLaserRumbleRa = fn::updateMecha__9FinalBoss + 0xD3C;
Hook g_actuator{fn::inputSetActuator__FiP12ActuatorData};
void actuatorHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_actuator.addr && GPR_U32(ctx, 31) == kLaserRumbleRa && GPR_U32(ctx, 4) == 0u && g_finalTarget > 0 && finalCoop(rdram))
    {
        const uint32_t pad = call(rdram, ctx, runtime, fn::inputGetPlayerPad__Fi, {uint32_t(g_finalTarget)});
        ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(pad)));
        static int s_logs = 0;
        if (s_logs++ < 8)
            std::fprintf(stderr, "[coop] Cerebulon: laser rumble on controller %u (player %d)\n", pad, g_finalTarget + 1);
    }
    g_actuator.orig(rdram, ctx, runtime);
}

// ------------------------------------------------------------------ spawn

constexpr uint32_t kVec = wotm::guestmem::kLayoutTop - 0x3C0;   // _fvector for setTrans and the hdHatTest normal (split4's and modes4's are at -0x400 and -0x3E0)

// hdHatTest(pos, normal, 5, false, 4096): distance from pos down to the ground below (gameGetStartPoint uses it to settle a point)
float hatTest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t pos, uint32_t normal)
{
    const PS2Runtime::RecompiledFunction f = runtime->lookupFunction(fn::hdHatTest__FP8_fvectorT0fbf);
    if (!f)
        return -1.f;
    const R5900Context saved = *ctx;
    ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(pos)));
    ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(normal)));
    ctx->r[6] = _mm_set_epi64x(0, 0);
    ctx->r[31] = _mm_set_epi64x(0, 0);
    ctx->f[12] = 5.f;
    ctx->f[13] = 4096.f;
    ctx->pc = fn::hdHatTest__FP8_fvectorT0fbf;
    f(rdram, ctx, runtime);
    wotmFinishGuestCall(rdram, ctx, runtime);
    const float d = ctx->f[0];
    *ctx = saved;
    return d;
}

// Call with floats (f12..f14) besides the integers; returns f0
float callF(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, std::initializer_list<uint32_t> ints,
            std::initializer_list<float> floats)
{
    const PS2Runtime::RecompiledFunction f = runtime->lookupFunction(addr);
    if (!f)
        return 0.f;
    const R5900Context saved = *ctx;
    int r = 4, k = 12;
    for (uint32_t a : ints)
        ctx->r[r++] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a)));
    for (float v : floats)
        ctx->f[k++] = v;
    ctx->r[31] = _mm_set_epi64x(0, 0);
    ctx->pc = addr;
    f(rdram, ctx, runtime);
    wotmFinishGuestCall(rdram, ctx, runtime);
    const float f0 = ctx->f[0];
    *ctx = saved;
    return f0;
}

// Puts monster m (player who) beside (ax, ay, az), on the line (rx, ry) at kSide per slot: P2 to the right, P3 to the left, P4 two
// slots to the right; a slot with no ground at the height (az +- 60, measured from 1000 above) or occupied moves on to the next. mat: spin matrix
// (setMat) or 0. Returns whether it found a free slot with ground.
constexpr float kSide = 150.f;
bool placeBeside(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m, int who, float ax, float ay, float az, float rx,
                 float ry, uint32_t mat)
{
    static const int kOrder[4][6] = {{1, -1, 2, -2, 3, -3}, {1, -1, 2, -2, 3, -3}, {-1, 1, -2, 2, -3, 3}, {2, -2, 1, -1, 3, -3}};
    const uint32_t cs = rd32(rdram, m + kCs) & 0x1FFFFFFFu;
    if (cs < 0x1000u)
        return false;
    for (int s = 0; s < 6; ++s)
    {
        const float off = kSide * float(kOrder[who & 3][s]), px = ax + rx * off, py = ay + ry * off;
        wrF(rdram, kVec, px);
        wrF(rdram, kVec + 4, py);
        wrF(rdram, kVec + 8, az + 1000.f);
        wrF(rdram, kVec + 12, 0.f);
        const float d = hatTest(rdram, ctx, runtime, kVec, kVec + 0x10);
        const float ground = az + 1000.f - d;
        if (!(d > 0.f && d < 2000.f) || std::fabs(ground - az) > 60.f)
            continue;
        wrF(rdram, kVec, px);
        wrF(rdram, kVec + 4, py);
        wrF(rdram, kVec + 8, ground + 20.f);
        wrF(rdram, kVec + 12, 0.f);
        call(rdram, ctx, runtime, fn::setTrans__7MonsterR8_fvector, {m, kVec});
        if (mat)
            call(rdram, ctx, runtime, fn::setMat__7MonsterRA3_A3_f, {m, mat});
        call(rdram, ctx, runtime, fn::hdReparentCsGrid__FP3_cs, {cs});
        if (!wotm_split4::nearOther(rdram, who))
            return true;
    }
    return false;
}

// Side (horizontal, unit) of the spin matrix in mat (row 0; row 1, cs+0x30, is the front)
void sideOf(uint8_t *rdram, uint32_t mat, float &rx, float &ry)
{
    rx = rdF(rdram, mat);
    ry = rdF(rdram, mat + 4);
    const float l = std::sqrt(rx * rx + ry * ry);
    if (l < 1e-3f)
        rx = 1.f, ry = 0.f;
    else
        rx /= l, ry /= l;
}

// Ally that serves as the anchor for player who: the first other one in the stage, with a _cs
int anchorFor(uint8_t *rdram, int who, int n)
{
    for (int j = 0; j < n; ++j)
        if (j != who && !g_out[j])
            if (const uint32_t o = monster(rdram, j); o && (rd32(rdram, o + kCs) & 0x1FFFFFFFu) >= 0x1000u)
                return j;
    return -1;
}

// 3-Mile crater (stage 6): when the countdown ends, threeMileUpdateCountDown sets craterSwitched, lowers the water and takes only
// m_monsters[0] to the crater's fixed point (setTrans, spin in cs+0x68 and +0x1E8 at 500); the other players stayed where they were and
// could fall into the hole. During the call m_monsters[0] holds the first one still in (cinemaLead); on the swap, the others go to the
// leader's side, with the same spin and the same +0x1E8 (no ground check, as is normal on the swap: at 150 per slot at his height, and they fall to the
// bottom like him). [coop] crater line.
Hook g_craterCount{fn::threeMileUpdateCountDown__Fv};
int cinemaLead(uint8_t *rdram, int n);

void craterCountHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    // WOTM_PLANTSKIP=1: skips the first part of 3-Mile. The game ends the city part when the 4 chimneys (ids 0x2715 to 0x2718)
    // fall: threeMileStackDestroyed kills the AIs and starts the countdown (stackCountDown, 779 frames) which, when it ends, takes the players
    // to the crater and wakes the plant (threeMileUpdateCountDown -> PlantBoss::wakeUp). Here the 4 fall 3 s after the stage starts.
    static const bool skip = std::getenv("WOTM_PLANTSKIP") != nullptr;
    static bool skipped = false;
    if (skip && ctx->pc == g_craterCount.addr && rd32(rdram, kGameMode) == 1u)
    {
        const uint32_t frame = rd32(rdram, wotm::sym::g_frame);
        if (frame < 60u)
            skipped = false;
        else if (!skipped && frame > 180u)
        {
            skipped = true;
            for (uint32_t id = 0x2715u; id < 0x2719u; ++id)
                call(rdram, ctx, runtime, fn::threeMileStackDestroyed__Fi, {id});
            std::fprintf(stderr, "[coop] plant: first part skipped (4 chimneys knocked down)\n");
        }
    }
    const uint32_t ra = GPR_U32(ctx, 31);
    const int n = ctx->pc == g_craterCount.addr && rd32(rdram, kGameMode) == 1u ? players(rdram) : 0;
    if (!n)
    {
        g_craterCount.orig(rdram, ctx, runtime);
        return;
    }
    const bool before = rd32(rdram, wotm::sym::craterSwitched) != 0u;
    const int lead = cinemaLead(rdram, n);
    const uint32_t p1 = rd32(rdram, kMonsters), lm = monster(rdram, lead);
    if (lead > 0)
        wr32(rdram, kMonsters, lm);
    g_craterCount.orig(rdram, ctx, runtime);
    if (lead > 0)
    {
        wotmFinishGuestCall(rdram, ctx, runtime, ra);
        wr32(rdram, kMonsters, p1);
    }
    if (before || !rd32(rdram, wotm::sym::craterSwitched))
        return;
    const uint32_t lcs = rd32(rdram, lm + kCs) & 0x1FFFFFFFu;
    if (lcs < 0x1000u)
        return;
    const float ax = rdF(rdram, lcs + 0x10), ay = rdF(rdram, lcs + 0x14), az = rdF(rdram, lcs + 0x18), yaw = rdF(rdram, lcs + 0x68);
    const uint32_t fall = rd32(rdram, lm + 0x1E8);
    // side: row 0 of the leader's matrix rebuilt with the new spin (as tokyoUpdate does after touching cs+0x68)
    call(rdram, ctx, runtime, fn::mathfRotMatrixRPH__FPA3_fP8_fvector, {lcs + 0x20, lcs + 0x60});
    float rx, ry;
    sideOf(rdram, lcs + 0x20, rx, ry);
    for (int k = 0; k < n; ++k)
    {
        const uint32_t m = monster(rdram, k);
        if (!m || k == lead || g_out[k])
            continue;
        const uint32_t cs = rd32(rdram, m + kCs) & 0x1FFFFFFFu;
        if (cs < 0x1000u)
            continue;
        const bool ok = placeBeside(rdram, ctx, runtime, m, k, ax, ay, az, rx, ry, 0u);
        if (!ok)   // the crater floor does not yet respond to hdHatTest on the swap: place at the leader's height, and the player falls to the bottom like him
        {
            const float off = kSide * float(k == 2 ? -1 : k == 3 ? 2 : 1);
            wrF(rdram, kVec, ax + rx * off);
            wrF(rdram, kVec + 4, ay + ry * off);
            wrF(rdram, kVec + 8, az);
            wrF(rdram, kVec + 12, 0.f);
            call(rdram, ctx, runtime, fn::setTrans__7MonsterR8_fvector, {m, kVec});
            call(rdram, ctx, runtime, fn::hdReparentCsGrid__FP3_cs, {cs});
        }
        wrF(rdram, cs + 0x68, yaw);
        call(rdram, ctx, runtime, fn::mathfRotMatrixRPH__FPA3_fP8_fvector, {cs + 0x20, cs + 0x60});
        wr32(rdram, m + 0x1E8, fall);
        std::fprintf(stderr, "[coop] crater: player %d beside %d%s\n", k + 1, lead + 1, ok ? "" : " (ground not checked)");
    }
}



// Spawn: players 2 to 4 beside the anchor ally (P1, or the first one still in; whoever respawns: revive), facing
// the same way. With no slot with ground there, or P1 at spawn: the stage's point and, if it lands on top of another player (list 0 of a point, or
// the crater), a point around it at 150 or 260 with ground at the height it fell from (a building roof or hole rejects the point)
void startPointHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t m = GPR_U32(ctx, 5) & 0x1FFFFFFFu, ra = ctx->pc == g_startPoint.addr ? GPR_U32(ctx, 31) : 0u;
    const int n = ra ? players(rdram) : 0;
    const int who = n ? wotm_modes4::playerOf(rdram, m, n) : -1;
    g_startPoint.orig(rdram, ctx, runtime);
    if (who < 0 || ctx->pc != ra)
        return;
    const uint32_t cs = rd32(rdram, m + kCs) & 0x1FFFFFFFu;
    if (cs < 0x1000u)
        return;
    const float ox = rdF(rdram, cs + 0x10), oy = rdF(rdram, cs + 0x14), oz = rdF(rdram, cs + 0x18);
    if (const int a = who > 0 ? anchorFor(rdram, who, n) : -1; a >= 0)
    {
        const uint32_t acs = rd32(rdram, monster(rdram, a) + kCs) & 0x1FFFFFFFu;
        float rx, ry;
        sideOf(rdram, acs + 0x20, rx, ry);
        if (placeBeside(rdram, ctx, runtime, m, who, rdF(rdram, acs + 0x10), rdF(rdram, acs + 0x14), rdF(rdram, acs + 0x18), rx, ry, acs + 0x20))
        {
            std::fprintf(stderr, "[coop] start: player %d beside %d (%.0f,%.0f,%.0f)\n", who + 1, a + 1, rdF(rdram, cs + 0x10),
                         rdF(rdram, cs + 0x14), rdF(rdram, cs + 0x18));
            return;
        }
        {
            const float ax = rdF(rdram, acs + 0x10), ay = rdF(rdram, acs + 0x14), az = rdF(rdram, acs + 0x18);
            wrF(rdram, kVec, ax);
            wrF(rdram, kVec + 4, ay);
            wrF(rdram, kVec + 8, az + 1000.f);
            wrF(rdram, kVec + 12, 0.f);
            const float d = hatTest(rdram, ctx, runtime, kVec, kVec + 0x10);
            std::fprintf(stderr, "[coop] start: no spot beside %d at (%.0f,%.0f,%.0f), its ground at %.0f; stage start point of %d (%.0f,%.0f,%.0f)\n", a + 1,
                         ax, ay, az, double(az + 1000.f - d), who + 1, ox, oy, oz);
        }
        wrF(rdram, kVec, ox);   // no spot: back to the stage start point
        wrF(rdram, kVec + 4, oy);
        wrF(rdram, kVec + 8, oz);
        wrF(rdram, kVec + 12, 0.f);
        call(rdram, ctx, runtime, fn::setTrans__7MonsterR8_fvector, {m, kVec});
        call(rdram, ctx, runtime, fn::hdReparentCsGrid__FP3_cs, {cs});
    }
    if (!wotm_split4::nearOther(rdram, who))
        return;
    const float x = rdF(rdram, cs + 0x10), y = rdF(rdram, cs + 0x14), z = rdF(rdram, cs + 0x18);
    auto place = [&](float px, float py, float pz) {
        wrF(rdram, kVec, px);
        wrF(rdram, kVec + 4, py);
        wrF(rdram, kVec + 8, pz);
        wrF(rdram, kVec + 12, 0.f);
        call(rdram, ctx, runtime, fn::setTrans__7MonsterR8_fvector, {m, kVec});
        call(rdram, ctx, runtime, fn::hdReparentCsGrid__FP3_cs, {cs});
    };
    bool ok = false;
    float fx = x, fy = y;
    bool haveFallback = false;
    for (int r = 0; r < 2 && !ok; ++r)
        for (int k = 0; k < 8 && !ok; ++k)
        {
            const float a = 0.785398f * float((k + 2 * who) % 8), rad = r ? 260.f : 150.f;   // each player starts from a different direction
            const float px = x + rad * std::cos(a), py = y + rad * std::sin(a);
            wrF(rdram, kVec, px);
            wrF(rdram, kVec + 4, py);
            wrF(rdram, kVec + 8, z + 1000.f);
            wrF(rdram, kVec + 12, 0.f);
            const float d = hatTest(rdram, ctx, runtime, kVec, kVec + 0x10);
            const float ground = z + 1000.f - d;
            if (!(d > 0.f && d < 2000.f) || std::fabs(ground - z) > 40.f)
                continue;
            if (!haveFallback)
                fx = px, fy = py, haveFallback = true;
            place(px, py, ground + 20.f);
            ok = !wotm_split4::nearOther(rdram, who);
        }
    if (!ok)
        place(haveFallback ? fx : x + 150.f, haveFallback ? fy : y, z + 50.f);
    std::fprintf(stderr, "[coop] start: player %d beside (%.0f,%.0f,%.0f)%s\n", who + 1, rdF(rdram, cs + 0x10), rdF(rdram, cs + 0x14),
                 rdF(rdram, cs + 0x18), ok ? "" : " ground not verified");
}

// ------------------------------------------------------------------ cutscenes

// doSetPlayerPos(pos, mat, act): the script puts m_monsters[idx] (or an AI) at pos with the rotation mat. With P1 (idx 0), the other
// players go beside it, facing the same way, and appear in the scene.
Hook g_setPlayerPos{fn::doSetPlayerPos__FP8_fvectorRA3_A3_fP12ActPlayerPos}, g_triggerAnim{fn::triggerAnimation__FP11DelayActionP7ActAnim};
// Who plays the role of P1 in the script: P1 itself, or, with P1 out of the stage, the first one still in (m_monsters[0] swapped during the call)
int cinemaLead(uint8_t *rdram, int n)
{
    for (int k = 0; k < n; ++k)
        if (!g_out[k] && monster(rdram, k))
            return k;
    return 0;
}
void setPlayerPosHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_setPlayerPos.addr ? players(rdram) : 0;
    const uint32_t pos = GPR_U32(ctx, 4) & 0x1FFFFFFFu, mat = GPR_U32(ctx, 5) & 0x1FFFFFFFu, act = GPR_U32(ctx, 6) & 0x1FFFFFFFu,
                   ra = GPR_U32(ctx, 31);
    const bool p1 = n && (rd32(rdram, act + 8) & 0x1FFFFu) == 0u;   // idx 0 and the AI bit at 0
    const int lead = p1 ? cinemaLead(rdram, n) : 0;
    const uint32_t saved = rd32(rdram, kMonsters);
    if (lead > 0)
        wr32(rdram, kMonsters, monster(rdram, lead));
    g_setPlayerPos.orig(rdram, ctx, runtime);
    if (lead > 0)
    {
        wotmFinishGuestCall(rdram, ctx, runtime, ra);
        wr32(rdram, kMonsters, saved);
    }
    if (!p1 || ctx->pc != ra)
        return;
    const float ax = rdF(rdram, pos), ay = rdF(rdram, pos + 4), az = rdF(rdram, pos + 8);
    float rx, ry;
    sideOf(rdram, mat, rx, ry);
    for (int k = 1; k < n; ++k)
        if (const uint32_t m = monster(rdram, k); m && !g_out[k] && k != lead)
        {
            const bool ok = placeBeside(rdram, ctx, runtime, m, k, ax, ay, az, rx, ry, mat);
            std::fprintf(stderr, "[coop] cutscene: player %d beside %d%s\n", k + 1, std::max(lead, 0) + 1, ok ? "" : " (no spot with ground)");
        }
}

// triggerAnimation(da, act): script animation. P1's (ACTANIM_PLAYER, obj 0) also plays on the other players, in the same slot of their
// m_anims (animationSetSpeed 1 and animationTransitionInto 200, as retail does on P1; the end of the action follows P1's)
constexpr uint32_t kAnims = 0x1CF0, kHandle = kVec + 0x20;   // Monster::m_anims (_animHandle, 0x10 each); copy of the handle passed by value
void triggerAnimHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_triggerAnim.addr ? players(rdram) : 0;
    const uint32_t act = GPR_U32(ctx, 5) & 0x1FFFFFFFu, ra = GPR_U32(ctx, 31);
    const uint32_t flags = n ? rd32(rdram, act + 0xC) : 0u;
    const bool p1 = n && (flags & 0x1800u) == 0x800u && rd32(rdram, act + 8) == 0u;
    const int lead = p1 ? cinemaLead(rdram, n) : 0;
    const uint32_t saved = rd32(rdram, kMonsters);
    if (lead > 0)
        wr32(rdram, kMonsters, monster(rdram, lead));
    g_triggerAnim.orig(rdram, ctx, runtime);
    if (lead > 0)
    {
        wotmFinishGuestCall(rdram, ctx, runtime, ra);
        wr32(rdram, kMonsters, saved);
    }
    if (!p1 || ctx->pc != ra)
        return;
    const uint32_t slot = flags >> 16;
    for (int k = 1; k < n; ++k)
        if (const uint32_t m = monster(rdram, k); m && !g_out[k] && k != lead)
        {
            const uint32_t h = m + kAnims + 0x10u * slot;
            if (!rd32(rdram, h))   // no _animCharInstance
                continue;
            wotm::guestmem::copy(rdram, kHandle, rdram + h, 0x10);
            callF(rdram, ctx, runtime, fn::animationSetSpeed__FG11_animHandlef, {kHandle}, {1.f});
            callF(rdram, ctx, runtime, fn::animationTransitionInto__FR11_animHandlefii, {h, 1u, 1u}, {200.f});
            std::fprintf(stderr, "[coop] cutscene: animation %u of player %d also on %d\n", slot, lead + 1, k + 1);
        }
}

// Cutscenes with 3 and 4 players (split4 quadrants, in the campaign and in versus): Monster::updateCinema skips the movie with START on
// controllers 0 and 1 (inputGetInput(8, 0) and (8, 1)); players 3 and 4 (controllers 2 and 3) skip through the same path (movieAborted,
// fadeOutAndIn 4 and stopAllActiveActions through the TaskManager in 30 fields). endCinema sets the cut (+0xD90 and +0xD98) only on cameras
// 0 and 1; cameras 2 and 3 get the same, otherwise they come back from the cutscene sliding from wherever the scene left them. Log line: [coop] cutscene skipped.
constexpr uint32_t kCamReset = 0xD90, kCamCut = 0xD98;
Hook g_updCinema{fn::updateCinema__7Monster}, g_endCinema{fn::endCinema__FP11DelayActionP9ActCinema};

void updCinemaHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_updCinema.addr ? wotm_split4::splitPlayers(rdram) : 0;
    g_updCinema.orig(rdram, ctx, runtime);
    if (n < 3 || !rd32(rdram, wotm::sym::moviePlaying) || rd32(rdram, wotm::sym::movieAborted) || rd32(rdram, kGame + 0x120454u) ||
        rd32(rdram, kGame + 0x120458u))
        return;
    for (int p = 2; p < n; ++p)
        if (call(rdram, ctx, runtime, fn::inputGetInput__Fii, {8u, uint32_t(p)}))
        {
            wr32(rdram, wotm::sym::movieAborted, 1u);
            call(rdram, ctx, runtime, fn::fadeOutAndIn__7TheGamei, {kGame, 4u});
            call(rdram, ctx, runtime, fn::add__11TaskManagerPFv_Uii,
                 {wotm::sym::x_11TaskManager_global, fn::stopAllActiveActions__14ActionDispatchv, 30u});
            std::fprintf(stderr, "[coop] cutscene skipped by player %d\n", p + 1);
            return;
        }
}

// Monster::cleanUpForMovie (cloak off, fire put out, effects attached to the monster hidden): the stages (vegas, ufo, tokyo, canyon2,
// 3-Mile, plant, final) call it only on m_monsters[0] before a cutscene. Called with it (P1, or whoever the hooks put in its
// place), it applies to every player still in.
Hook g_cleanUp{fn::cleanUpForMovie__7Monster};
void cleanUpHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t m = GPR_U32(ctx, 4) & 0x1FFFFFFFu, ra = GPR_U32(ctx, 31);
    const int n = ctx->pc == g_cleanUp.addr ? players(rdram) : 0;
    g_cleanUp.orig(rdram, ctx, runtime);
    if (!n || m != (rd32(rdram, kMonsters) & 0x1FFFFFFFu))
        return;
    wotmFinishGuestCall(rdram, ctx, runtime, ra);
    for (int i = 0; i < n; ++i)
        if (const uint32_t o = monster(rdram, i); o && o != m && !g_out[i])
            call(rdram, ctx, runtime, fn::cleanUpForMovie__7Monster, {o});
}

void endCinemaHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_endCinema.addr ? wotm_split4::splitPlayers(rdram) : 0;
    const bool ending = rd32(rdram, wotm::sym::s_endingActions) != 0u;   // only marks the end; the cameras are left for the next endCinema
    const uint32_t ra = GPR_U32(ctx, 31);
    g_endCinema.orig(rdram, ctx, runtime);
    if (n < 3 || ending)
        return;
    wotmFinishGuestCall(rdram, ctx, runtime, ra);
    for (int c = 2; c < n; ++c)
    {
        wr32(rdram, kCameras + kCamStride * uint32_t(c) + kCamReset, 1u);
        wr32(rdram, kCameras + kCamStride * uint32_t(c) + kCamCut, 1u);
    }
}

// ------------------------------------------------------------------ lives and victory

void resolveHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    hudRestore(rdram);
    const int n = ctx->pc == g_resolve.addr ? players(rdram) : 0;
    if (!n || rd32(rdram, kGameMode) != 1u)
    {
        g_resolve.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t game = GPR_U32(ctx, 4), ra = GPR_U32(ctx, 31);
    ctx->pc = ra;
    const int ais = static_cast<int32_t>(rd32(rdram, kNumAIs));
    bool aiLeft = ais == 0;
    for (int i = 0; i < ais; ++i)
        if (const uint32_t m = monster(rdram, 4 + i); m && !rd8(rdram, m + kOut))
            aiLeft = true;
    for (int i = 0; i < n; ++i)
    {
        const uint32_t m = monster(rdram, i);
        if (!m || g_out[i] || !rd8(rdram, m + kOut))
            continue;
        const int32_t lives = static_cast<int32_t>(rd32(rdram, kLives + 4u * uint32_t(i)));
        if (lives > 1)
            revive(rdram, ctx, runtime, i, lives - 1);   // without going back to the Shell: the screen does not fade out for the others
        else if (inFight(n, i) >= 1)
            eliminate(rdram, ctx, runtime, i, n);
        else
        {   // the last one: game over through the Shell (EvaluateOnePlayerStoryStatus, dialog 1)
            call(rdram, ctx, runtime, fn::rtReturnToShell__Fii, {1u, 0x1Eu});
            call(rdram, ctx, runtime, fn::fadeOut__7TheGamei, {game, 4u});
        }
    }
    const uint32_t level = rd32(rdram, kLevelId);
    if (aiLeft || level == 3u || level == 6u || level == 9u || level == 10u || level == 11u)
        return;
    // the AIs are gone: the victory pose goes to the first player still alive in the stage
    for (int i = 0; i < n; ++i)
    {
        const uint32_t p = monster(rdram, i);
        if (!p || g_out[i] || rd8(rdram, p + kDead) || !(rdF(rdram, p + kHealth) > 0.f))
            continue;
        if (rd8(rdram, p + kVictorious))
        {
            call(rdram, ctx, runtime, fn::rtReturnToShell__Fii, {0u, 0x1Eu});
            call(rdram, ctx, runtime, fn::fadeOut__7TheGamei, {game, 4u});
        }
        else
        {
            const uint32_t st = rd32(rdram, p + kState) & 0x1FFFFFFFu;
            if (st >= 0x1000u && rd32(rdram, st) != 0x40u && call(rdram, ctx, runtime, fn::transitionOK__12StateVictory, {p + kVictoryState}))
                call(rdram, ctx, runtime, fn::enterNewState__7MonsterP12MonsterState, {p, p + kVictoryState});
        }
        return;
    }
}

void evalStoryHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    hudRestore(rdram);
    const int n = ctx->pc == g_evalStory.addr ? players(rdram) : 0;
    const int32_t r = static_cast<int32_t>(GPR_U32(ctx, 5));
    if (!n || r != 1)
    {
        g_evalStory.orig(rdram, ctx, runtime);
        return;
    }
    // with no AI alive, death becomes victory (like retail; in 3-Mile after the crater, only with more than 2 dead heads): the original decides
    if (call(rdram, ctx, runtime, fn::GetNumAIsAlive__7TheGame, {kGame}) == 0u &&
        !(rd32(rdram, kLevelId) == 6u && rd32(rdram, wotm::sym::craterSwitched) && static_cast<int32_t>(rd32(rdram, wotm::sym::numDeadHeads)) <= 2))
    {
        g_evalStory.orig(rdram, ctx, runtime);
        return;
    }
    const uint32_t ra = GPR_U32(ctx, 31);
    ctx->pc = ra;
    for (int i = 0; i < n; ++i)
    {
        const uint32_t m = monster(rdram, i);
        if (!m || g_out[i] || rdF(rdram, m + kHealth) > 0.f)
            continue;
        const int32_t lives = static_cast<int32_t>(rd32(rdram, kLives + 4u * uint32_t(i))) - 1;
        if (lives <= 0)
        {
            eliminate(rdram, ctx, runtime, i, n);
            continue;
        }
        revive(rdram, ctx, runtime, i, lives);
    }
    if (inFight(n, -1) == 0)
    {
        std::fprintf(stderr, "[coop] everyone out of lives: game over\n");
        wotm_modes4::tailDialog(rdram, ctx, runtime, 1, ra);
        return;
    }
    if (rd32(rdram, wotm::sym::gUseUnifiedView))
        call(rdram, ctx, runtime, fn::LeaveUnifiedView__7CamerasUi, {0xCu});
    wr32(rdram, kInSession, 1u);
}

// Player 1's tokens times 1 + 0.1 per player (only inside EvaluateOnePlayerStoryStatus)
void grandTotalHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t ra = GPR_U32(ctx, 31);
    const int n = ctx->pc == g_grandTotal.addr && ra > g_evalStory.addr && ra < g_evalStory.addr + 0x3CCu ? players(rdram) : 0;
    g_grandTotal.orig(rdram, ctx, runtime);
    if (!n || ctx->pc != ra)
        return;
    const int32_t t = static_cast<int32_t>(GPR_U32(ctx, 2)), out = static_cast<int32_t>(std::lround(double(t) * (1.0 + 0.1 * n)));
    SET_GPR_S32(ctx, 2, out);
    std::fprintf(stderr, "[coop] player 1 tokens: %d x %.1f = %d\n", t, 1.0 + 0.1 * n, out);
}

// After InitPlayers (whoever left shows up again; on retry, cameras and the start screen). When the scheduler pauses InitPlayers
// midway (the retry in the Capitol), the resume does not go through the hook: it stays pending for the first SetOkToUnify (okToUnifyHook)
void initPlayersAfter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const bool was[4], bool remapped)
{
    int n = players(rdram);
    if (!n && wotm_lms::on() && (remapped || was[0] || was[1] || was[2] || was[3]))
        n = std::clamp(static_cast<int32_t>(rd32(rdram, kNumPlayers)), 1, 4);   // PLAY AGAIN in last monster standing (m_mode 2 and 3)
    if (!n)
        return;
    for (int i = 0; i < n; ++i)
        if (const uint32_t m = monster(rdram, i); m && (was[i] || remapped))
        {
            if (was[i])
            {
                call(rdram, ctx, runtime, fn::hierSetCsDrawMe__FP3_csUc, {rd32(rdram, m + kCs), 1u});
                call(rdram, ctx, runtime, fn::setShadowOnOff__7Monsterb, {m, 1u});
            }
            wr32(rdram, wotm_split4::camera(i) + wotm_split4::kCamPov, 0u);
            call(rdram, ctx, runtime, fn::SetCameraToFollowMonster__7CamerasiP7Monster, {uint32_t(i), m});
        }
    if (remapped)
    {   // retry in the same session: the start screen comes back (on a fresh load gameReestablishViews already rebuilt it). ra must not be 0:
        // the split4 hook only builds the quadrants when the call returns to ra; this one is from an empty retail function
        const R5900Context saved = *ctx;
        ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(kGame));
        ctx->r[31] = _mm_set_epi64x(0, static_cast<int64_t>(fn::EvaluateTwoPlayerCoopStatus__5Shelli));
        ctx->pc = fn::gameReestablishViews__7TheGame;
        runtime->lookupFunction(fn::gameReestablishViews__7TheGame)(rdram, ctx, runtime);
        wotmFinishGuestCall(rdram, ctx, runtime, fn::EvaluateTwoPlayerCoopStatus__5Shelli);   // until it returns to ra (pause midway)
        *ctx = saved;
        dbgSchedule("after the retry", 120);
    }
    std::fprintf(stderr, "[coop] stage %u with %d players (%d lives each)\n", rd32(rdram, kShell + 0x2BB0), n,
                 static_cast<int32_t>(rd32(rdram, kLives)));
}

void initPlayersHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t ra = ctx->pc == g_initPlayers.addr ? GPR_U32(ctx, 31) : 0u;
    hudRestore(rdram);
    if (!ra)
    {
        g_initPlayers.orig(rdram, ctx, runtime);
        return;
    }
    InitAfter a;
    a.on = true;
    std::copy(g_out, g_out + 4, a.was);
    if (g_initAfter.on)   // the previous one is still pending: what it was going to redo still applies
    {
        for (int i = 0; i < 4; ++i)
            a.was[i] = a.was[i] || g_initAfter.was[i];
        a.remapped = g_initAfter.remapped;
    }
    std::fill(g_out, g_out + 4, false);
    a.remapped = a.remapped || g_views != 0;
    if (g_views)
        for (int v = 0; v < 4; ++v)
            wr32(rdram, kViewSlot + 4u * uint32_t(v), g_viewSlotSaved[v]);
    g_views = 0;
    wotm_split4::g_coopViews = 0;
    g_initAfter = a;
    g_initPlayers.orig(rdram, ctx, runtime);
    if (ctx->pc != ra)
    {
        std::fprintf(stderr, "[coop] InitPlayers paused midway: cameras and screen on the next fight frame\n");
        return;
    }
    g_initAfter.on = false;
    initPlayersAfter(rdram, ctx, runtime, a.was, a.remapped);
}

// ------------------------------------------------------------------ no tutorial on stage 1 (adventure with 1 to 4 players)
// The hint boxes (Hud::addTextBoxMessage: grapple, energy, special weapon; all on HUD 0) and the 3 hint power-ups that
// centralInitAfter places in Midtown Park (types 10 to 12, which only open a box) do not appear.
Hook g_textBox{fn::addTextBoxMessage__3Hudi}, g_createPowerUp{fn::CreatePowerUp__8PowerUpsiUcP8_fvector};

void textBoxHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == g_textBox.addr && rd32(rdram, kGameMode) == 1u && rd32(rdram, kLevelId) == 1u)
    {
        ctx->pc = GPR_U32(ctx, 31);
        return;
    }
    g_textBox.orig(rdram, ctx, runtime);
}

void createPowerUpHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t ra = GPR_U32(ctx, 31), type = GPR_U32(ctx, 5);
    if (ctx->pc == g_createPowerUp.addr && ra >= fn::centralInitAfter__Fv && ra < fn::centralInitAfter__Fv + 0x118u && type >= 10u && type <= 12u)
    {
        SET_GPR_S32(ctx, 2, -1);
        ctx->pc = ra;
        return;
    }
    g_createPowerUp.orig(rdram, ctx, runtime);
}

// ------------------------------------------------------------------ ending: each hero's movie
// Shell::GenesisMovie queues player 1's chain (the "_p" nextMovie, which leads to the "_g" and from there to the credits, 19). With more
// players, playMovie swaps the credits for the next partner's "_p" (same table as retail, keyed by the monster without the variant);
// the credits come after the last one. A hero with no movie of their own or with the same movie as an earlier one is left out.
Hook g_genesis{fn::GenesisMovie__5Shell}, g_playMovie{fn::playMovie__Fv};
std::vector<uint32_t> g_endings;

uint32_t endingMovie(uint32_t sel)
{
    switch (sel)
    {
    case 0x20: return 0x15;
    case 0x60: return 0x16;
    case 0xA0: return 0x17;
    case 0x40: return 0x19;
    case 0x140: return 0x1A;
    case 0x80: return 0x1B;
    case 0x100: return 0x1C;
    case 0xE0: return 0x1E;
    default: return 0;
    }
}

void genesisHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const int n = ctx->pc == g_genesis.addr ? players(rdram) : 0;
    g_genesis.orig(rdram, ctx, runtime);
    g_endings.clear();
    std::vector<uint32_t> seen{rd32(rdram, wotm::sym::nextMovie)};
    for (int i = 1; i < n; ++i)
    {
        const uint32_t sel = rd32(rdram, wotm_modes4::kMonsterSel + 4u * uint32_t(i)), mv = endingMovie(sel & ~0x1Fu);
        if (!mv || std::find(seen.begin(), seen.end(), mv) != seen.end())
            continue;
        seen.push_back(mv);
        g_endings.push_back(mv);
        std::fprintf(stderr, "[coop] ending: movie %u of player %d queued\n", mv, i + 1);
    }
}

void playMovieHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t next = rd32(rdram, wotm::sym::nextMovie);
    if (next == 3u)
        g_endings.clear();
    if (!g_endings.empty() && next == 19u && rd32(rdram, wotm::sym::movieEnable) == 1u && rd32(rdram, wotm::sym::needOutro))
    {
        wr32(rdram, wotm::sym::nextMovie, g_endings.front());
        g_endings.erase(g_endings.begin());
    }
    g_playMovie.orig(rdram, ctx, runtime);
}

// ------------------------------------------------------------------ diagnostics (WOTM_COOPLOG, WOTM_COOPKILL)

// WOTM_COOPLOG=1: after each exit (and at the start of the fight), [cooplog] lines with the state of the views: viewInfo (cs, def, viewport,
// ownCs), each view's camera (monster, POV, cs), each player (cs, drawMe, m_cameraView, m_playerNum, health) and each HUD bar
// (+0xF4: drawMe and position). Position of a point in a view: (right, forward, up) on the axes of the view's _cs, the approximate screen
// sx, sy (-1..1 = inside the view; the ViewDef's screen distance over the half width/height) and the game's frustum test
// (viewInFOV with extension 0 against the planes of the view's worldCtx, the ones from the last viewUpdate): "fov 0" with sx, sy inside = wrong culling.
// WOTM_COOPKILL=<order>[@<seconds>] (e.g. 213@6): knocks the players out in that order (1 to 4), one every N seconds of fight outside
// a cutscene (default 6), through the same request as key 8 of the F1 menu (g_wotmCheatKill); turns on WOTM_COOPLOG.
struct DbgPt
{
    float r = 0, f = 0, u = 0, sx = 0, sy = 0;
    int fov = -1;
};
DbgPt dbgPoint(uint8_t *rdram, int v, const float p[3])
{
    DbgPt d;
    const uint32_t vi = wotm::sym::viewInfo + 0x14u * uint32_t(v), cs = rd32(rdram, vi) & 0x1FFFFFFFu, def = rd32(rdram, vi + 4) & 0x1FFFFFFFu;
    if (cs < 0x1000u || def < 0x1000u)
        return d;
    float l[3] = {};
    for (uint32_t r = 0; r < 3; ++r)
        for (uint32_t k = 0; k < 3; ++k)
            l[r] += rdF(rdram, cs + 0x20u + 0x10u * r + 4u * k) * (p[k] - rdF(rdram, cs + 0x10u + 4u * k));
    d.r = l[0], d.f = l[1], d.u = l[2];
    const float fov = rdF(rdram, def), aspect = rdF(rdram, def + 0x20);
    const float hw = float(dbgRd16(rdram, def + 4) >> 1), hh = float(dbgRd16(rdram, def + 6)) * 0.5f;
    if (d.f > 1.f && hw > 0.f && hh > 0.f)
    {
        d.sx = fov * d.r / d.f / hw;
        d.sy = fov * aspect * d.u / d.f / hh;
    }
    const uint32_t w = wotm::sym::worldCtx + 0x1F0u * uint32_t(v) + 0xF0u;   // fovNormsTP[2][4][4]
    d.fov = 1;
    for (uint32_t i = 0; i < 2 && d.fov; ++i)
        for (uint32_t j = 0; j < 3; ++j)
        {
            const uint32_t n = w + 0x40u * i + 0x10u * j;
            const float dot = rdF(rdram, n) * p[0] + rdF(rdram, n + 4) * p[1] + rdF(rdram, n + 8) * p[2];
            if (dot < rdF(rdram, w + 0x40u * i + 0x30u + 4u * j))
            {
                d.fov = 0;
                break;
            }
        }
    return d;
}

int dbgPlayerOf(uint8_t *rdram, uint32_t m)
{
    m &= 0x1FFFFFFFu;
    for (int i = 0; i < 4 && m; ++i)
        if (monster(rdram, i) == m)
            return i + 1;
    return 0;
}

void dbgDump(uint8_t *rdram, const char *tag)
{
    const int n = players(rdram), nv = std::min<int>(int(rd32(rdram, wotm::sym::viewNumViews)), 4);
    std::fprintf(stderr, "[cooplog] %s: g_frame %u, views %d (g_views %d:", tag, rd32(rdram, wotm::sym::g_frame), nv, g_views);
    for (int v = 0; v < g_views; ++v)
        std::fprintf(stderr, " %d=P%d", v, g_map[v] + 1);
    std::fprintf(stderr, "), unified %u, cutscene %d\n", rd32(rdram, wotm::sym::gUseUnifiedView), int(wotm_split4::g_cinemaFull));
    for (int v = 0; v < 4; ++v)
    {
        const uint32_t vi = wotm::sym::viewInfo + 0x14u * uint32_t(v), cam = wotm_split4::camera(v);
        const uint32_t vcs = rd32(rdram, vi) & 0x1FFFFFFFu, ccs = rd32(rdram, cam + kCamCs) & 0x1FFFFFFFu;
        int owner = -1;   // camera whose _cs the view uses
        for (int c = 0; c < 4 && owner < 0; ++c)
            if (vcs && (rd32(rdram, wotm_split4::camera(c) + kCamCs) & 0x1FFFFFFFu) == vcs)
                owner = c;
        const uint32_t def = rd32(rdram, vi + 4) & 0x1FFFFFFFu;
        std::fprintf(stderr, "[cooplog]   view %d%s: cs %x (camera %d) own %x def %x (w %u h %u fov %.0f cx %d cy %d) vp %d | camera %d: P%d pov %d cs %x\n", v,
                     v < nv ? "" : " (out)", vcs, owner, rd32(rdram, vi + 0x10) & 0x1FFFFFFFu, def, def ? dbgRd16(rdram, def + 4) : 0u,
                     def ? dbgRd16(rdram, def + 6) : 0u, def ? rdF(rdram, def) : 0.f, def ? int32_t(rd32(rdram, def + 0x18)) : 0,
                     def ? int32_t(rd32(rdram, def + 0x1C)) : 0, int32_t(rd32(rdram, vi + 8)), v,
                     dbgPlayerOf(rdram, rd32(rdram, cam + wotm_split4::kCamMonster)), int32_t(rd32(rdram, cam + wotm_split4::kCamPov)), ccs);
        if (v < nv && vcs)
        {   // what the last viewUpdate(v) wrote: eye (-eo) against the view's _cs, and the planes (normal and threshold) in worldCtx
            const uint32_t w = wotm::sym::worldCtx + 0x1F0u * uint32_t(v);
            std::fprintf(stderr, "[cooplog]     worldCtx %d: eye (%.0f,%.0f,%.0f) cs (%.0f,%.0f,%.0f); planes", v, -rdF(rdram, w + 0x20), -rdF(rdram, w + 0x24),
                         -rdF(rdram, w + 0x28), rdF(rdram, vcs + 0x10), rdF(rdram, vcs + 0x14), rdF(rdram, vcs + 0x18));
            for (uint32_t i = 0; i < 2; ++i)
                for (uint32_t j = 0; j < 3; ++j)
                {
                    const uint32_t nn = w + 0xF0u + 0x40u * i + 0x10u * j;
                    std::fprintf(stderr, " [%.2f %.2f %.2f >= %.0f]", rdF(rdram, nn), rdF(rdram, nn + 4), rdF(rdram, nn + 8), rdF(rdram, w + 0xF0u + 0x40u * i + 0x30u + 4u * j));
                }
            std::fprintf(stderr, "; def planes");
            for (uint32_t k = 0; k < 8; ++k)
                std::fprintf(stderr, " %.2f/%.2f/%.2f", rdF(rdram, def + 0x30 + 0x10 * k), rdF(rdram, def + 0x34 + 0x10 * k), rdF(rdram, def + 0x38 + 0x10 * k));
            std::fprintf(stderr, "\n");
        }
    }
    for (int i = 0; i < n; ++i)
    {
        const uint32_t m = monster(rdram, i), cs = m ? rd32(rdram, m + kCs) & 0x1FFFFFFFu : 0u;
        if (!cs)
            continue;
        const float p[3] = {rdF(rdram, cs + 0x10), rdF(rdram, cs + 0x14), rdF(rdram, cs + 0x18)};
        std::fprintf(stderr, "[cooplog]   P%d: cs %x drawMe %u cameraView %d playerNum %d health %.0f out %d at (%.0f,%.0f,%.0f)", i + 1, cs,
                     rdram[cs + 0xC], int32_t(rd32(rdram, m + kCameraView)), int32_t(rd32(rdram, m + kPlayerNum)), rdF(rdram, m + kHealth),
                     int(g_out[i]), p[0], p[1], p[2]);
        for (int v = 0; v < nv; ++v)
        {
            const DbgPt d = dbgPoint(rdram, v, p);
            std::fprintf(stderr, " | v%d f %.0f screen (%.2f,%.2f) fov %d", v, d.f, d.sx, d.sy, d.fov);
        }
        std::fprintf(stderr, "\n");
    }
    for (int h = 0; h < 4; ++h)
    {
        const uint32_t hud = kGame + kHudStride * uint32_t(h), bar = rd32(rdram, hud + 0xF4) & 0x1FFFFFFFu;
        if (bar < 0x1000u || bar + 0x60u > PS2_RAM_SIZE)
            continue;
        const float p[3] = {rdF(rdram, bar + 0x10), rdF(rdram, bar + 0x14), rdF(rdram, bar + 0x18)};
        const int v = int32_t(rd32(rdram, hud));
        std::fprintf(stderr, "[cooplog]   HUD %d (view %d, viewSlot %u -> P%d): bar %x drawMe %u", h, v, rd32(rdram, kViewSlot + 4u * uint32_t(h)),
                     dbgPlayerOf(rdram, kSlots + kSlotStride * rd32(rdram, kViewSlot + 4u * uint32_t(h))), bar, rdram[bar + 0xC]);
        if (v >= 0 && v < nv)
        {
            const DbgPt d = dbgPoint(rdram, v, p);
            std::fprintf(stderr, " | in view %d: (right %.1f, forward %.1f, up %.1f) screen (%.2f,%.2f) fov %d", v, d.r, d.f, d.u, d.sx, d.sy, d.fov);
        }
        std::fprintf(stderr, "\n");
    }
}


std::string g_killOrder;
int g_killSecs = 6, g_killNext = 0;
uint32_t g_fightFrames = 0, g_lastFrame = 0, g_dumpAt = 0, g_killAt = 0;
char g_dumpTag[48] = {};

void dbgSchedule(const char *tag, uint32_t frames)
{
    if (!g_dbgLog)
        return;
    std::snprintf(g_dumpTag, sizeof g_dumpTag, "%s", tag);
    g_dumpAt = g_fightFrames + frames;
}

// Per frame (start of rtMain, okToUnify): counts fight frames outside cutscenes, fires the scripted deaths and the dumps
void dbgTick(uint8_t *rdram)
{
    // players of the co-op campaign or, in arcade and last monster standing, those of any fight (challenge and free for all, m_mode 2 and 3)
    const int dbgN = (wotm_arcade::on() || wotm_lms::on()) ? std::clamp(static_cast<int32_t>(rd32(rdram, kNumPlayers)), 1, 4) : players(rdram);
    if (!g_dbgLog || !dbgN)
        return;
    const uint32_t f = rd32(rdram, wotm::sym::g_frame);
    if (f == g_lastFrame)
        return;
    const bool fight = !rd32(rdram, wotm::sym::moviePlaying) && !rd32(rdram, wotm::sym::gUseUnifiedView) && rd32(rdram, kInSession);
    g_lastFrame = f;
    if (!fight)
        return;
    if (++g_fightFrames == 60)
        dbgSchedule("start of the fight", 0);
    if (g_dumpAt && g_fightFrames >= g_dumpAt)
    {
        g_dumpAt = 0;
        dbgDump(rdram, g_dumpTag);
    }
    if (!g_killOrder.empty())
    {   // script: only whoever the script knocks out leaves (the other players' health stays full; inv does not catch every death)
        const int n = dbgN;
        for (int i = 0; i < n; ++i)
        {
            const uint32_t m = monster(rdram, i);
            if (m && !g_out[i] && g_killOrder.find(char('1' + i)) >= size_t(g_killNext) && rdF(rdram, m + kHealth) > 0.f)
                wrF(rdram, m + kHealth, rdF(rdram, m + 0x448));   // max health
        }
        // and the enemy AIs' too: the bots do not finish the stage before the end of the script
        for (int i = 0, ais = static_cast<int32_t>(rd32(rdram, kNumAIs)); i < ais && i < 12; ++i)
            if (const uint32_t m = monster(rdram, 4 + i); m && rdF(rdram, m + kHealth) > 0.f)
                wrF(rdram, m + kHealth, rdF(rdram, m + 0x448));
    }
    if (g_killNext < int(g_killOrder.size()) && g_fightFrames >= uint32_t(g_killSecs) * 60u * uint32_t(g_killNext + 1))
    {
        const int who = g_killOrder[size_t(g_killNext++)] - '1';
        if (who >= 0 && who < 4)
        {
            g_wotmCheatKill = 1u << who;
            std::fprintf(stderr, "[cooplog] script: knocks out P%d (step %d of %zu)\n", who + 1, g_killNext, g_killOrder.size());
            char tag[48];
            std::snprintf(tag, sizeof tag, "step %d (P%d knocked out)", g_killNext, who + 1);
            dbgSchedule(tag, 150);
        }
    }
}

// WOTM_COOPRETRY=1 (retry test without a keyboard): on the game over dialog (the direct match one, wotm_overrides.cpp, and the arcade
// defeat, wotm_arcade.inc) a synthetic X at 4 s and at 8 s, through the same request as the mouse click in the menus (wotm_mouse.hpp,
// requestCross; the screen counts as a game screen with a mouse for an instant)
bool retryTest()
{
    static const bool s = [] { const char *e = std::getenv("WOTM_COOPRETRY"); return e && *e == '1'; }();
    return s;
}
void retryCross()
{
    std::thread([] {
        for (int k = 0; k < 2; ++k)
        {
            std::this_thread::sleep_for(std::chrono::seconds(4));
            for (int i = 0; i < 6; ++i)
            {
                wotm::mouse::gameMenu();
                if (i == 0)
                    wotm::mouse::requestCross(2);
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }
    }).detach();
}

// With the log: whoever marks a monster's death (setDead, StateDeath::transitionInto, death volume), with the frame and ra
Hook g_dbgSetDead{fn::setDead__7Monsterb}, g_dbgDeathInto{fn::transitionInto__10StateDeath},
    g_dbgDeathVol{fn::doDeathVolume__FP7MonsterP11TriggerHead}, g_dbgEnter{fn::enterNewState__7MonsterP12MonsterState};
void dbgDeathHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t pc = ctx->pc, a0 = GPR_U32(ctx, 4) & 0x1FFFFFFFu, a1 = GPR_U32(ctx, 5), ra = GPR_U32(ctx, 31);
    const Hook &h = pc == g_dbgSetDead.addr ? g_dbgSetDead : pc == g_dbgDeathInto.addr ? g_dbgDeathInto : pc == g_dbgEnter.addr ? g_dbgEnter : g_dbgDeathVol;
    const char *what = pc == g_dbgSetDead.addr ? "setDead" : pc == g_dbgDeathInto.addr ? "StateDeath::transitionInto" :
                       pc == g_dbgEnter.addr ? "enterNewState(death)" : "doDeathVolume";
    bool log = pc != g_dbgSetDead.addr || (a1 & 0xFFu);
    if (pc == g_dbgEnter.addr)
    {   // only entering the death state (StateDeath vtable in the first fields of the state)
        log = false;
        const uint32_t st = a1 & 0x1FFFFFFFu;
        for (uint32_t o = 0; o < 0x40u && st >= 0x1000u && st + o + 4u <= PS2_RAM_SIZE && !log; o += 4u)
            log = rd32(rdram, st + o) == wotm::sym::x_vt_10StateDeath;
    }
    int slot = -1;
    for (int i = 0; i < 9 && slot < 0; ++i)
        if (const uint32_t m = monster(rdram, i); m && a0 >= m && a0 < m + 0x11000u)
            slot = i;
    if (log)
        std::fprintf(stderr, "[cooplog] %s: monster %d (a0 %x a1 %x) ra %x g_frame %u\n", what, slot, a0, a1, ra,
                     rd32(rdram, wotm::sym::g_frame));
    h.orig(rdram, ctx, runtime);
}

void install(PS2Runtime &runtime)
{
    if (!wotm_split4::g_players)
        return;
    if (const char *e = std::getenv("WOTM_COOPKILL"); e && *e)
    {
        for (const char *p = e; *p && *p != '@'; ++p)
            if (*p >= '1' && *p <= '4')
                g_killOrder += *p;
        if (const char *at = std::strchr(e, '@'))
            g_killSecs = std::clamp(std::atoi(at + 1), 2, 120);
        g_dbgLog = true;
        std::fprintf(stderr, "[cooplog] death script: %s, one every %d s of fight\n", g_killOrder.c_str(), g_killSecs);
    }
    if (const char *e = std::getenv("WOTM_COOPLOG"); e && *e && *e != '0')
        g_dbgLog = true;
    struct H { Hook *h; PS2Runtime::RecompiledFunction fn; };
    const H hooks[] = {
        {&g_reestablish, &reestablishHook}, {&g_okToUnify, &okToUnifyHook}, {&g_startPoint, &startPointHook}, {&g_resolve, &resolveHook},
        {&g_evalStory, &evalStoryHook},     {&g_grandTotal, &grandTotalHook}, {&g_initPlayers, &initPlayersHook},
        {&g_textBox, &textBoxHook},         {&g_createPowerUp, &createPowerUpHook}, {&g_hudUpdate, &hudUpdateHook},
        {&g_highlights, &highlightsHook}, {&g_setPlayerPos, &setPlayerPosHook}, {&g_triggerAnim, &triggerAnimHook}, {&g_bossBar, &bossBarHook}, {&g_reparent, &reparentHook}, {&g_pickups, &pickupsHook},
        {&g_assBoss, &assBossHook}, {&g_spinUpd, &spinUpdHook}, {&g_spinHit, &spinHitHook}, {&g_cannon, &cannonHook}, {&g_bossState, &bossStateHook},
        {&g_bossHit, &bossHitHook}, {&g_genesis, &genesisHook}, {&g_playMovie, &playMovieHook},
        {&g_plantUpd, &plantUpdHook}, {&g_headHit, &headHitHook}, {&g_plantCam, &plantCamHook}, {&g_rootWake, &rootWakeHook}, {&g_rootUpd, &rootUpdHook},
        {&g_baseHit, &baseHitHook}, {&g_baseUpd, &baseUpdHook}, {&g_finalUpd, &finalUpdHook}, {&g_tazerUpd, &tazerUpdHook},
        {&g_tokyoUpd, &tokyoUpdHook}, {&g_craterCount, &craterCountHook}, {&g_updCinema, &updCinemaHook}, {&g_endCinema, &endCinemaHook},
        {&g_cleanUp, &cleanUpHook}, {&g_actuator, &actuatorHook},
    };
    for (const H &h : hooks)
        if (!(h.h->orig = runtime.lookupFunction(h.h->addr)))
        {
            std::fprintf(stderr, "[coop] off: function %x has no runtime function\n", h.h->addr);
            return;
        }
    for (const H &h : hooks)
        runtime.registerFunction(h.h->addr, h.fn);
    if (g_dbgLog)
        for (Hook *h : {&g_dbgSetDead, &g_dbgDeathInto, &g_dbgDeathVol, &g_dbgEnter})
            if ((h->orig = runtime.lookupFunction(h->addr)))
                runtime.registerFunction(h->addr, &dbgDeathHook);
    std::fprintf(stderr, "[coop] campaign with 2 to 4 players\n");
}
} // namespace wotm_coop
