// ABOUTME: Offline level reload (MODS.md, "Level patches"): F10 or WOTM_LEVELRELOAD file triggers an in-fight stage RESTART that
// ABOUTME: rereads the level patch, and WOTM_SPAWN places player 1 (and optional ring). Offline only: disabled in online/thin/headless.
#include "wotm_detmath.hpp"
#include "wotm_levelreload.hpp"
#include "wotm_training.h"

#include <atomic>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif

std::atomic<bool> g_wotmLevelReloadKey{false};   // F10 in the window (wotm_present.inc sets, EE thread consumes)

namespace wotm_levelreload
{
namespace lr = wotm::levelreload;

constexpr int64_t kExpireMs = 10000;
constexpr uint32_t kShell = wotm::sym::shellInfo, kGame = wotm::sym::shellGame;
constexpr uint32_t kPaused = 0x2BA4, kRestart = 0x2BA8, kInSession = 0x2BCC, kInMenus = 0x2BD0;
constexpr uint32_t kEvaluateGameStatus = wotm::fn::EvaluateGameStatus__5Shelli, kEvaluateGameStatusSize = 0x2A4;

PS2Runtime::RecompiledFunction g_origTime = nullptr, g_origDialog = nullptr, g_origSpawn = nullptr;
// Watcher thread lives until process exit: keep mutex/string/spawn alive past static teardown
std::mutex &g_mu = *new std::mutex;
std::string &g_fileStage = *new std::string;
lr::Spawn &g_spawn = *new lr::Spawn;
unsigned g_fileLoads = 0;
int64_t g_fileMs = 0, g_keyMs = 0;
bool g_pending = false, g_watchEnabled = false;

inline uint32_t rd32(const uint8_t *rdram, uint32_t a)
{
    uint32_t v = 0;
    std::memcpy(&v, rdram + (a & PS2_RAM_MASK), 4);
    return v;
}
inline void wr32(uint8_t *rdram, uint32_t a, uint32_t v) { wotm::guestmem::put<uint32_t>(rdram, a & PS2_RAM_MASK, v); }

inline bool offlineNow()
{
    return lr::reloadAllowed(wotm_netstatus::g_active, wotmThin() || wotmThinActive(), wotmHeadless());
}

bool fightFrame(const uint8_t *rdram)
{
    return rd32(rdram, kShell + kInSession) == 1 && rd32(rdram, wotm::sym::gRtReturn) == 0 && rd32(rdram, kShell + kPaused) == 0 &&
           rd32(rdram, wotm::sym::moviePlaying) == 0 && rd32(rdram, kGame + 0x120458) == 0 && rd32(rdram, kGame + 0x120454) == 0 &&
           rd32(rdram, kGame + 0x1204C0 + 0x109C) == 0;
}

void timeHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == wotm::fn::rtTimeToReturnToShell__Fv)
    {
        if (!offlineNow())
        {
            g_wotmLevelReloadKey.store(false);
            g_keyMs = g_fileMs = 0;
            g_pending = false;
            g_origTime(rdram, ctx, runtime);
            return;
        }
        const int64_t now = wotm_training::nowMs();
        static int64_t s_lastCall = 0;
        if (s_lastCall && now - s_lastCall > 1000)
        {
            if (g_keyMs) g_keyMs += now - s_lastCall;
            if (g_fileMs) g_fileMs += now - s_lastCall;
        }
        s_lastCall = now;
        if (g_pending)
        {
            std::fprintf(stderr, "[levels] reload: rtMain returned without pause dialog; request dropped\n");
            g_pending = false;
        }
        const unsigned loads = wotm_levelpatch::g_loads.load();
        static unsigned s_keyLoads = 0, s_fileLoads = 0;
        static std::string s_wantStage;
        if (g_wotmLevelReloadKey.exchange(false))
        {
            if (wotmLevelPatchActive() || g_watchEnabled)
                g_keyMs = now, s_keyLoads = loads;
        }
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (!g_fileStage.empty())
                s_wantStage.swap(g_fileStage), g_fileStage.clear(), g_fileMs = now, s_fileLoads = g_fileLoads;
        }
        if (g_keyMs && s_keyLoads != loads)
            g_keyMs = 0;
        if (g_fileMs && s_fileLoads != loads)
        {
            std::fprintf(stderr, "[levels] reload requested (file) before last stage load: already served\n");
            g_fileMs = 0;
        }
        if (g_keyMs && now - g_keyMs > kExpireMs)
            std::fprintf(stderr, "[levels] reload requested (F10) without a fight frame in 10 s: dropped\n"), g_keyMs = 0;
        if (g_fileMs && now - g_fileMs > kExpireMs)
            std::fprintf(stderr, "[levels] reload requested (file) without a fight frame in 10 s: dropped\n"), g_fileMs = 0;
        if (g_fileMs)
        {
            const std::string cur = wotm_levelpatch::stageName();
            if (cur != s_wantStage)
            {
                std::fprintf(stderr, "[levels] reload requested (file) for %s, but stage is %s: ignored\n", s_wantStage.c_str(), cur.c_str());
                g_fileMs = 0;
            }
        }
        if ((g_keyMs || g_fileMs) && fightFrame(rdram))
        {
            std::fprintf(stderr, "[levels] reload requested (%s): %s\n", g_fileMs ? "file" : "F10", wotm_levelpatch::stageName().c_str());
            g_keyMs = g_fileMs = 0;
            wr32(rdram, kShell + kPaused, 1);
            wotm_modes4::call(rdram, ctx, runtime, wotm::fn::rtReturnToShell__Fii, {2u, 0u});
            g_pending = true;
        }
    }
    g_origTime(rdram, ctx, runtime);
}

void dialogHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ctx->pc == wotm::fn::displayDialog__Fi && g_pending)
    {
        g_pending = false;
        const uint32_t ra = GPR_U32(ctx, 31);
        if (offlineNow() && GPR_U32(ctx, 4) == 0 && ra >= kEvaluateGameStatus && ra < kEvaluateGameStatus + kEvaluateGameStatusSize)
        {
            const uint32_t cont = rd32(rdram, kShell + 0x2B48);
            wr32(rdram, kShell + 0x2B40, cont);
            wr32(rdram, kShell + 0x2B44, cont);
            wr32(rdram, kShell + 0x2B4C, 0);
            wr32(rdram, kShell + 0x2B50, 0);
            wr32(rdram, kShell + kRestart, 1);
            wr32(rdram, kShell + kInMenus, 1);
            wr32(rdram, kShell + kInSession, 0);
            wr32(rdram, kShell + kPaused, 0);
            if (!rd32(rdram, kGame + 0x1204C0 + 0x109C))
                wotm_modes4::call(rdram, ctx, runtime, wotm::fn::snd_StopAllSounds, {0u});
            wr32(rdram, wotm::sym::gExitDialog, 0);
            wotm_training::g_inFight = false;
            ctx->pc = ra;
            return;
        }
        std::fprintf(stderr, "[levels] reload: displayDialog(%u) outside EvaluateGameStatus; skipped\n", GPR_U32(ctx, 4));
    }
    g_origDialog(rdram, ctx, runtime);
}

#ifndef __EMSCRIPTEN__
void watch(std::filesystem::path file)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::file_time_type last = fs::last_write_time(file, ec);
    if (ec) last = {};
    std::string lastText;
    if (std::ifstream in(file, std::ios::binary); in)
        lastText.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const fs::file_time_type t = fs::last_write_time(file, ec);
        if (ec || t == last) continue;
        std::ifstream in(file, std::ios::binary);
        if (!in) continue;
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string stage;
        lr::Spawn sp;
        if (!lr::parseReloadFile(text, stage, sp)) continue;
        last = t;
        if (text == lastText) continue;
        lastText = text;
        std::lock_guard<std::mutex> lk(g_mu);
        g_spawn = sp;
        g_fileStage = stage;
        g_fileLoads = wotm_levelpatch::g_loads.load();
    }
}
#endif

// End of TheGame::gameGetStartPoint(m): places player 1 (and optional ring) at WOTM_SPAWN / reload-file coordinates, offline only.
void placeAtSpawn(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t m)
{
    if (!offlineNow())
        return;
    lr::Spawn sp;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        sp = g_spawn;
    }
    m &= PS2_RAM_MASK;
    if (!sp.on || m < 0x1000u)
        return;
    int k = -1;
    for (int i = 0; i < 16 && k < 0; ++i)
        if ((rd32(rdram, kGame + 0x120380 + 4 * uint32_t(i)) & PS2_RAM_MASK) == m)
            k = i;
    if (k < 0 || (k > 0 && sp.ring <= 0.f))
        return;
    const uint32_t cs = rd32(rdram, m + 0xC) & PS2_RAM_MASK;
    if (cs < 0x1000u)
        return;
    if (k > 0)
    {
        const int players = int(rd32(rdram, kShell + 0x2BB4)), ais = int(rd32(rdram, kShell + 0x2BB8));
        const int total = players - 1 + ais, t = k < 4 ? k - 1 : players - 1 + (k - 4);
        if (t < 0 || t >= total || total <= 0)
            return;
        const double a = double(sp.heading + 360.f * float(t) / float(total)) * 0.017453292519943295;
        const float x = sp.x + sp.ring * float(wotm::detmath::sin(a));
        const float y = sp.y + sp.ring * float(wotm::detmath::cos(a));
        sp.heading = float(wotm::detmath::atan2(double(sp.x - x), double(sp.y - y)) * 57.29577951308232);
        sp.x = x;
        sp.y = y;
    }
    using wotm_coop::kVec;
    wotm::guestmem::put<float>(rdram, kVec & PS2_RAM_MASK, sp.x);
    wotm::guestmem::put<float>(rdram, (kVec + 4) & PS2_RAM_MASK, sp.y);
    wotm::guestmem::put<float>(rdram, (kVec + 8) & PS2_RAM_MASK, sp.z + 1000.f);
    wotm::guestmem::put<float>(rdram, (kVec + 12) & PS2_RAM_MASK, 0.f);
    const float d = wotm_coop::hatTest(rdram, ctx, runtime, kVec, kVec + 0x10);
    const float z = d > 0.f && d < 2000.f ? sp.z + 1000.f - d + 20.f : sp.z;
    wotm::guestmem::put<float>(rdram, (kVec + 8) & PS2_RAM_MASK, z);
    wotm_modes4::call(rdram, ctx, runtime, wotm::fn::setTrans__7MonsterR8_fvector, {m, kVec});
    wotm_coop::callF(rdram, ctx, runtime, wotm::fn::setRot__7Monsterfff, {m}, {sp.heading * 0.017453292f, 0.f, 0.f});
    wotm_modes4::call(rdram, ctx, runtime, wotm::fn::hdReparentCsGrid__FP3_cs, {cs});
    std::fprintf(stderr, "[levels] spawn override: %s at (%.0f, %.0f, %.0f), heading %.0f%s\n",
                 k == 0 ? "player 1" : k < 4 ? "player 2..4" : "AI", sp.x, sp.y, z, sp.heading,
                 d > 0.f && d < 2000.f ? "" : " (no floor below)");
}

void spawnHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t m = GPR_U32(ctx, 5);
    g_origSpawn(rdram, ctx, runtime);
    placeAtSpawn(rdram, ctx, runtime, m);
}
} // namespace wotm_levelreload

void wotmLevelReloadInstall(PS2Runtime &runtime)
{
    using namespace wotm_levelreload;
    const auto envOn = [](const char *k) { const char *v = std::getenv(k); return v && *v && std::strcmp(v, "0") != 0; };
    const bool netEnv = envOn("WOTM_NET") || envOn("WOTM_NETTOKEN") || envOn("WOTM_NETCLOCK") || envOn("WOTM_NETJOIN") || envOn("WOTM_NETWATCH");
    if (!lr::reloadAllowed(netEnv || wotm_netstatus::g_active, wotmThin(), wotmHeadless()))
        return;
    bool wantSpawnHook = false;
    if (const char *s = std::getenv("WOTM_SPAWN"); s && *s)
    {
        lr::Spawn sp;
        if (lr::parseSpawnEnv(s, sp))
        {
            g_spawn = sp;
            wantSpawnHook = true;
            std::fprintf(stderr, "[levels] player 1 spawn at (%.0f, %.0f, %.0f), heading %.0f%s (WOTM_SPAWN)\n", sp.x, sp.y, sp.z, sp.heading,
                         sp.ring > 0.f ? ", ring around" : "");
        }
        else
            std::fprintf(stderr, "[levels] invalid WOTM_SPAWN (\"%s\"; use x,y,z,heading[,ring])\n", s);
    }
    if (const char *e = std::getenv("WOTM_LEVELPATCH"); e && *e && std::atoi(e) <= 0)
        return;
    if (!(g_origTime = runtime.lookupFunction(wotm::fn::rtTimeToReturnToShell__Fv)) ||
        !(g_origDialog = runtime.lookupFunction(wotm::fn::displayDialog__Fi)))
        return;
    runtime.registerFunction(wotm::fn::rtTimeToReturnToShell__Fv, &timeHook);
    runtime.registerFunction(wotm::fn::displayDialog__Fi, &dialogHook);
    const char *f = std::getenv("WOTM_LEVELRELOAD");
    if (f && *f)
    {
        g_watchEnabled = true;
        wantSpawnHook = true;
#ifndef __EMSCRIPTEN__
        std::thread(watch, std::filesystem::path(f)).detach();
        std::fprintf(stderr, "[levels] level reload (offline): F10 or file %s (\"<STAGE> <counter>\")\n", f);
#endif
    }
    if (wantSpawnHook && (g_origSpawn = runtime.lookupFunction(wotm::fn::gameGetStartPoint__7TheGameP7Monster)))
        runtime.registerFunction(wotm::fn::gameGetStartPoint__7TheGameP7Monster, &spawnHook);
}
