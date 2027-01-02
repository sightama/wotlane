// wotm_snd.inc: native sound (included by wotm_live.inc, at global scope in ps2_runtime.cpp). Always on.
// Replaces the EE's lib989snd snd_* functions (which send RPC commands to 989snd on the IOP) with the engine in
// native/wotm_snd.hpp (WoTM repo): banks are read from the disc, and sounds and streams are mixed on the host. Because of this
// the sound IRX modules (LIBSD, 989SND, 989ERR) are not loaded into the emulated IOP. Formats and API are in docs/FORMATOS.md
// ("Som").
// PS2X_SND_LOG=1: one log line per call (except the per-frame ones: volume/pan, "still playing").
#if __has_include("wotm_snd.hpp")
#include "raylib.h"   // before the engine: enables Engine::startOutput (AudioStream)
#include "wotm_syms.h"   // wotm::sym / wotm::fn: ELF addresses by name (tools/native_syms.py --gen)
#include "wotm_snd.hpp"
#include "wotm_soundstream.hpp"   // what the game has playing, for a thin spectator's frames (wotm_thin.inc)
#include "wotm_mods.hpp"   // fake LSNs for the files in mods/
#include "wotm_disc.hpp"   // Shell bank for the pause panel (panelShellBank)
#include "../wotm_settings.hpp"   // this PC's effects and music volume (wotmApplyAudioSettings)
#include <cctype>
#include <cstring>
#include "Stubs/CD.h"   // from src/lib/Kernel, a public include dir of ps2_runtime (MSVC also found it next to the includer)
#include <fstream>
#include <iterator>
#include <map>
#include "wotm_bigfight.hpp"   // m_monsters past 16 (monsterById)
#ifdef __EMSCRIPTEN__
#include "../wotm_web.h"   // wotmWebRangeDiscRead: a stream loader's read of the range disc
#endif
#define WOTM_HAVE_SND 1
bool wotmGameStopping();   // wotm_overrides.cpp: the game is stopping, or its network match is over (rejected, desynced, lost)

namespace wotm_snd_hooks
{
using wotm::snd::Engine;

static bool g_log = false;
void preloadOwnBanks();   // the customs' own sound banks (below)
static PS2Runtime::RecompiledFunction g_origLoadModule = nullptr;
// What the game has playing, kept from its calls when this game sends a thin spectator's frames (WOTM_THIN_STREAM) or checks them
// (WOTM_THIN_SELFTEST): wotm_soundstream.hpp, read by wotmSoundLive
static wotm::soundstream::Tracker g_live;
static bool g_track = false;
template <class F> inline void track(F f)
{
    if (g_track)
        f(g_live);
}
// and where the game placed each sound it plays: calcDualMonoMixVolPan's arguments, paired with the calls after it that pass on the volume
// and pan it computed (wotm_soundstream.hpp LastPlace), so a thin spectator hears it mixed for its own seat's listener
static wotm::soundstream::LastPlace g_lastPlace;
static PS2Runtime::RecompiledFunction g_origMixVolPan = nullptr;
// a call that plays or sets sound `h` with this volume and pan: placed when it passes on what the game computed just before, else not
inline void placeIfComputed(uint32_t h, int32_t vol, int32_t pan)
{
    if (g_track && h)
        g_live.placeBy(h, vol, pan, g_lastPlace);
}

inline uint32_t arg(R5900Context *ctx, int i) { return getRegU32(ctx, 4 + i); }   // a0..a3, t0..t3 (EABI: 8 in registers)
inline int32_t sarg(R5900Context *ctx, int i) { return static_cast<int32_t>(getRegU32(ctx, 4 + i)); }
inline uint32_t stackArg(uint8_t *rdram, R5900Context *ctx, uint32_t off)
{
    uint32_t v = 0;
    std::memcpy(&v, rdram + ((getRegU32(ctx, 29) + off) & PS2_RAM_MASK), 4);
    return v;
}

// Game callback (almost always soundPlayCB: *user = value). 989snd calls it on the next snd_FlushSoundCommands; here it's called
// immediately.
inline void callGuest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, uint32_t fn, uint32_t a0, uint32_t a1)
{
    if (!fn)
        return;
    PS2Runtime::RecompiledFunction f = rt->lookupFunction(fn);
    if (!f)
        return;
    const R5900Context saved = *ctx;
    ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0)));
    ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a1)));
    ctx->r[31] = _mm_set_epi64x(0, 0);
    ctx->pc = fn;
    f(rdram, ctx, rt);
    wotmFinishGuestCall(rdram, ctx, rt);
    *ctx = saved;
}

// LSN -> bytes: loose files (cdRoot, the runtime's LBNs) or the ISO from PS2X_CD_IMAGE
// Where a disc LSN is on this PC: a file of the extracted disc, or the ISO. false: on neither (a mod's LSN is not a disc LSN)
inline bool discLocation(uint32_t lsn, std::filesystem::path &path, uint64_t &offset, const char *&from)
{
    const ps2_stubs::CdDebugSnapshot snap = ps2_stubs::getCdDebugSnapshot();
    for (const auto &f : snap.files)
        if (lsn >= f.baseLbn && lsn < f.baseLbn + f.sectors)
        {
            if (f.hostPath.empty())   // a file the disc lists with no host copy: read from the ISO
                break;
            path = f.hostPath;
            offset = uint64_t(lsn - f.baseLbn) * 2048;
            from = "discroot";
            return true;
        }
    if (snap.cdImage.empty())
        return false;
    path = snap.cdImage;
    offset = uint64_t(lsn) * 2048;
    from = "ISO";
    return true;
}
// A read of `sectors` sectors from this LSN can go through on this PC: it starts in a mod's file that is there, or all of it is inside
// a file of the extracted disc or inside the ISO. A read of any other span may fail every time, on every PC
inline bool sectorsReadable(uint32_t lsn, uint32_t sectors)
{
    if (wotm::mods::Registry::isModLsn(lsn))
    {
        const auto *f = wotm::mods::Registry::get().findLsn(lsn);
        std::error_code ec;
        return f && std::filesystem::is_regular_file(f->host, ec);   // past the file's end a mod's read gives zeros
    }
    std::filesystem::path path;
    uint64_t offset = 0;
    const char *from = "?";
    return discLocation(lsn, path, offset, from) && wotm::disc::sectorsIn(path, offset, sectors);
}
// The game's wait for a stream's header or a bank (Engine::readForGame): only for a span this PC can read, so a read that fails for
// good fails at once, the same on every PC; and it ends when the game stops or its match is over
static std::atomic<bool> g_gameReadWaiting{false};   // the game's thread waits for a sound read to go through (wotmPaused)
inline const Engine::GameWait *gameWait()
{
    static const Engine::GameWait wait{sectorsReadable, [] { return wotmGameStopping(); }, [](bool on) { g_gameReadWaiting = on; }};
    return &wait;
}
inline bool readLsnRaw(uint32_t lsn, uint32_t sectors, uint8_t *dst, const char *&from)
{
    from = "discroot";
    const size_t bytes = size_t(sectors) * 2048;
    if (wotm::mods::Registry::isModLsn(lsn))   // bank or music from mods/ (wotm_mods.inc returned the fake LSN from fileCdSearchFile)
    {
        from = "mods";
        return wotm::mods::Registry::get().read(lsn, sectors, dst, bytes);
    }
    std::memset(dst, 0, bytes);
    std::filesystem::path path;
    uint64_t offset = 0;
    if (!discLocation(lsn, path, offset, from))
        return false;
#ifdef __EMSCRIPTEN__
    // a thread other than the main one (the sound engine's stream loader): the range disc read outside the file system's lock, which
    // the main thread's own reads hold across their fetch; Firefox serves no worker's request while the main thread waits on it
    if (bool ok = false; wotmWebRangeDiscRead(path.c_str(), offset, bytes, dst, ok))
        return ok;
#endif
    std::ifstream in(path, std::ios::binary);
    if (!in.seekg(static_cast<std::streamoff>(offset)))
        return false;
    in.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(bytes));
    return in.gcount() > 0;
}
// WOTM_SND_READFAIL=<n> (a test): on this PC each read of the game's own sound data (a stream's header, a bank: the hooks that pass
// gameWait, on the game's thread) fails its first n tries, as a line that is down a while in the browser. The match goes on the same
// on every PC (tools/net_checks.py sound_reads_fail_one_pc)
static thread_local bool t_gameSoundRead = false;   // the game's thread is inside a hook that reads its sound data
struct GameSoundRead
{
    GameSoundRead() { t_gameSoundRead = true; }
    ~GameSoundRead() { t_gameSoundRead = false; }
};
inline bool failGameSoundRead(uint32_t lsn, uint32_t sectors)
{
    static const int tries = std::getenv("WOTM_SND_READFAIL") ? std::max(0, std::atoi(std::getenv("WOTM_SND_READFAIL"))) : 0;
    if (!tries || !t_gameSoundRead)
        return false;
    static std::map<uint64_t, int> failed;   // tries failed so far, by LSN and sector count (only the game's thread gets here)
    int &n = failed[(uint64_t(lsn) << 32) | sectors];
    if (n >= tries)
        return false;
    ++n;
    return true;
}
inline bool readLsn(uint32_t lsn, uint32_t sectors, uint8_t *dst)
{
    if (failGameSoundRead(lsn, sectors))
        return wotmBoot("sound: LSN %u, %u sectors FAILED (WOTM_SND_READFAIL)", lsn, sectors), false;
    const char *from = "?";
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = readLsnRaw(lsn, sectors, dst, from);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    wotmBoot("sound: LSN %u, %u sectors (%s) in %.1f ms%s", lsn, sectors, from, ms, ok ? "" : " FAILED");
    return ok;
}

#define SND_LOG(...) do { if (g_log) std::fprintf(stderr, "[snd] " __VA_ARGS__); } while (0)

// --- system and banks
void startSoundSystem(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    const bool ok = Engine::get().startOutput();
    if (Engine::get().hasSink() && !Engine::get().frameLocked())   // the browser's worklet, not locked to the game frame: a thread keeps it fed
        Engine::get().startOutputThread(wotm::snd::web::kAheadFree);   // 100 ms ahead
    std::fprintf(stderr, "[snd] snd_StartSoundSystem: native sound %s\n", ok ? "on (48 kHz)" : "has NO audio output (did InitAudioDevice fail?)");
    if (const char *m = std::getenv("WOTM_MUTE"); m && m[0] == '1')   // raylib's master volume: sound and movies
    {
        if (IsAudioDeviceReady())   // not in the browser, where the worklet's gain below is the mute and raylib's device is not open
            SetMasterVolume(0.0f);
#ifdef __EMSCRIPTEN__
        wotm::snd::web::setGain(0.0f);   // the worklet output is not raylib's
#endif
        std::fprintf(stderr, "[snd] muted (WOTM_MUTE)\n");
    }
    setReturnS32(ctx, 1);
}
void stopSoundSystem(uint8_t *, R5900Context *, PS2Runtime *) { Engine::get().stopAll(); }
void ret0(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnS32(ctx, 0); }   // FlushSoundCommands, ResolveBankXREFS...
void getTick(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnU32(ctx, Engine::get().tickCount()); }
// The narrator's cry bank (playMonsterCry, below): kept outside the game's banks, and unloaded whenever the game loads one of its
// own banks (the game checks free SRAM, which counts every bank in the engine, before loading the fight's banks)
static uint32_t g_cryBank = 0;
static uint32_t g_lastBankLsn = 0;   // the LSN of the bank the game loaded last (WOTM_SND_BANKCHURN)
static std::string g_cryFile;
static void dropCryBank()
{
    if (!g_cryBank) return;
    Engine::get().unloadBank(g_cryBank);
    g_cryBank = 0;
    g_cryFile.clear();
}
void bankLoadByLoc(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    dropCryBank();
    preloadOwnBanks();
    g_lastBankLsn = arg(ctx, 0);
    const GameSoundRead reading;
    const uint32_t h = Engine::get().loadBank(arg(ctx, 0), arg(ctx, 1), gameWait());
    setReturnU32(ctx, h);
}
void bankLoadByLocCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    dropCryBank();
    preloadOwnBanks();
    g_lastBankLsn = arg(ctx, 0);
    const GameSoundRead reading;
    const uint32_t h = Engine::get().loadBank(arg(ctx, 0), arg(ctx, 1), gameWait());
    callGuest(rdram, ctx, rt, arg(ctx, 2), h, arg(ctx, 3));
}
void unloadBank(uint8_t *, R5900Context *ctx, PS2Runtime *) { SND_LOG("UnloadBank %#x\n", arg(ctx, 0)); Engine::get().unloadBank(arg(ctx, 0)); }
void unloadBankCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    SND_LOG("UnloadBank_CB %#x\n", arg(ctx, 0));
    Engine::get().unloadBank(arg(ctx, 0));
    callGuest(rdram, ctx, rt, arg(ctx, 1), 0, arg(ctx, 2));
}
void sramFree(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnS32(ctx, Engine::get().sramFree()); }

// --- master volume and modes
void setMasterVolume(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    SND_LOG("SetMasterVolume group %d = %#x\n", sarg(ctx, 0), sarg(ctx, 1));
    Engine::get().setMasterVolume(sarg(ctx, 0), sarg(ctx, 1));
    track([&](auto &t) { t.master(sarg(ctx, 0), sarg(ctx, 1)); });
}
void getMasterVolume(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnS32(ctx, Engine::get().masterVolume(sarg(ctx, 0))); }
void setPlaybackMode(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().setMono(sarg(ctx, 0) == 1);
    track([&](auto &t) { t.mono(sarg(ctx, 0) == 1); });
}

// --- effects: snd_PlaySoundVolPanPMPB(bank, sound, vol, pan, pitchMod, pitchBend) [, cb, user]
inline uint32_t playFromArgs(R5900Context *ctx)
{
    const uint32_t h = Engine::get().play(arg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2), sarg(ctx, 3), sarg(ctx, 4), sarg(ctx, 5));
    SND_LOG("Play bank %#x sound %d vol %#x pan %d pm %d pb %d -> %u\n", arg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2), sarg(ctx, 3),
            sarg(ctx, 4), sarg(ctx, 5), h);
    track([&](auto &t) { t.play(h, Engine::get().bankLsn(arg(ctx, 0)), sarg(ctx, 1), sarg(ctx, 2), sarg(ctx, 3), sarg(ctx, 4), sarg(ctx, 5)); });
    placeIfComputed(h, sarg(ctx, 2), sarg(ctx, 3));
    return h;
}
void playSound(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnU32(ctx, playFromArgs(ctx)); }
void playSoundCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const uint32_t cb = arg(ctx, 6), user = arg(ctx, 7);
    const uint32_t h = playFromArgs(ctx);
    callGuest(rdram, ctx, rt, cb, h, user);
}
void stopSound(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    SND_LOG("Stop %u\n", arg(ctx, 0));
    Engine::get().stop(arg(ctx, 0));
    track([&](auto &t) { t.stop(arg(ctx, 0)); });
}
void pauseSound(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().pause(arg(ctx, 0), true);
    track([&](auto &t) { t.pause(arg(ctx, 0), true); });
}
void continueSound(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().pause(arg(ctx, 0), false);
    track([&](auto &t) { t.pause(arg(ctx, 0), false); });
}
void stopAllSounds(uint8_t *, R5900Context *, PS2Runtime *)
{
    SND_LOG("StopAllSounds\n");
    Engine::get().stopAll();
    track([&](auto &t) { t.stopAll(); });
}
void pauseGroups(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    SND_LOG("PauseAllSoundsInGroup %#x\n", arg(ctx, 0));
    Engine::get().pauseGroups(arg(ctx, 0), true);
    track([&](auto &t) { t.refreshPaused([](uint32_t h) { return Engine::get().paused(h); }); });
}
void continueGroups(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    SND_LOG("ContinueAllSoundsInGroup %#x\n", arg(ctx, 0));
    Engine::get().pauseGroups(arg(ctx, 0), false);
    track([&](auto &t) { t.refreshPaused([](uint32_t h) { return Engine::get().paused(h); }); });
}
// "still playing": returns the handle itself, or 0 once the sound has finished
void isPlaying(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnU32(ctx, Engine::get().playing(arg(ctx, 0)) ? arg(ctx, 0) : 0u); }
void isPlayingCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const uint32_t h = arg(ctx, 0);
    callGuest(rdram, ctx, rt, arg(ctx, 1), Engine::get().playing(h) ? h : 0u, arg(ctx, 2));
}
void setVolPan(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().setVolPan(arg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2));
    track([&](auto &t) { t.volPan(arg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2)); });
    placeIfComputed(arg(ctx, 0), sarg(ctx, 1), sarg(ctx, 2));
}
void setPitchBend(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().setPBend(arg(ctx, 0), sarg(ctx, 1));
    track([&](auto &t) { t.pBend(arg(ctx, 0), sarg(ctx, 1)); });
}
void setPitchMod(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().setPMod(arg(ctx, 0), sarg(ctx, 1));
    track([&](auto &t) { t.pMod(arg(ctx, 0), sarg(ctx, 1)); });
}
// snd_SetSoundParams(handle, mask, vol, pan, pitchMod, pitchBend) [, cb, user]
void setParams(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    Engine::get().setParams(arg(ctx, 0), arg(ctx, 1), sarg(ctx, 2), sarg(ctx, 3), sarg(ctx, 4), sarg(ctx, 5));
    track([&](auto &t) { t.params(arg(ctx, 0), arg(ctx, 1), sarg(ctx, 2), sarg(ctx, 3), sarg(ctx, 4), sarg(ctx, 5)); });
    if (arg(ctx, 1) & 5u)   // the volume or the pan (a call with one of them only is no placement's)
        placeIfComputed(arg(ctx, 0), (arg(ctx, 1) & 1u) ? sarg(ctx, 2) : -1, (arg(ctx, 1) & 4u) ? sarg(ctx, 3) : -1);
}
void setParamsCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    setParams(rdram, ctx, rt);
    callGuest(rdram, ctx, rt, arg(ctx, 6), 0, arg(ctx, 7));
}

// --- .VPK/.VAG streams: snd_PlayVAGStreamByLoc(lsn, lsn2, off1, off2, vol, pan, group, queue, [stack] flags) [, cb, user on stack]
// The header is waited for as gameWait says (#642)
inline uint32_t playStreamFromArgs(uint8_t *rdram, R5900Context *ctx)
{
    const GameSoundRead reading;
    const uint32_t h = Engine::get().playStream(arg(ctx, 0), sarg(ctx, 4), sarg(ctx, 5), sarg(ctx, 6), gameWait());
    if (arg(ctx, 1) || arg(ctx, 2) || arg(ctx, 3) || arg(ctx, 7))
        std::fprintf(stderr, "[snd] PlayVAGStream with unhandled parameters: lsn2 %u off %u/%u queue %u\n", arg(ctx, 1), arg(ctx, 2),
                     arg(ctx, 3), arg(ctx, 7));
    SND_LOG("PlayVAGStream lsn %u vol %#x pan %d group %d flags %#x -> %u\n", arg(ctx, 0), sarg(ctx, 4), sarg(ctx, 5), sarg(ctx, 6),
            stackArg(rdram, ctx, 0), h);
    track([&](auto &t) { t.stream(h, arg(ctx, 0), sarg(ctx, 4), sarg(ctx, 5), sarg(ctx, 6)); });
    return h;
}
void playStream(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) { setReturnU32(ctx, playStreamFromArgs(rdram, ctx)); }
void playStreamCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const uint32_t cb = stackArg(rdram, ctx, 8), user = stackArg(rdram, ctx, 0x10);
    const uint32_t h = playStreamFromArgs(rdram, ctx);
    callGuest(rdram, ctx, rt, cb, h, user);
}
void stopAllStreams(uint8_t *, R5900Context *, PS2Runtime *)
{
    SND_LOG("StopAllStreams\n");
    Engine::get().stopAllStreams();
    track([&](auto &t) { t.stopAllStreams(); });
}
// calcDualMonoMixVolPan(pos, minDist, maxDist, &vol, &pan, mute): the game's own, unchanged; then the placement it computed, kept for
// the calls after it (g_lastPlace). Only while sounds are tracked (the copy, the round trip)
void mixVolPan(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const uint32_t pos = arg(ctx, 0) & PS2_RAM_MASK, volAt = arg(ctx, 3) & PS2_RAM_MASK, panAt = arg(ctx, 4) & PS2_RAM_MASK;
    const bool inRam = pos <= PS2_RAM_SIZE - 12u && volAt <= PS2_RAM_SIZE - 4u && panAt <= PS2_RAM_SIZE - 4u;
    wotm::soundstream::Place p;
    p.minDist = sarg(ctx, 1), p.maxDist = sarg(ctx, 2);
    if (inRam)
        std::memcpy(p.pos, rdram + pos, sizeof p.pos);   // where the sound is as the game is asked
    g_origMixVolPan(rdram, ctx, rt);
    int32_t vol = 0, pan = 0;
    if (inRam)
        std::memcpy(&vol, rdram + volAt, sizeof vol), std::memcpy(&pan, rdram + panAt, sizeof pan);
    g_lastPlace.computed(p, vol, pan);   // (outside RAM: volume 0, no placement)
}
// Streaming init: doesn't set the lib's gStreamingInited, so snd_StreamSafeCd* keep going straight to sceCdRead
void initVagStreaming(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnS32(ctx, 1); }
void isStreamBufferedCB(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { callGuest(rdram, ctx, rt, arg(ctx, 1), 1, arg(ctx, 2)); }
void ret1(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnS32(ctx, 1); }

// Funnel for every command to the IOP: only commands that none of the hooks above cover reach this
void unhandledCommand(uint8_t *, R5900Context *ctx, PS2Runtime *)
{
    static uint64_t seen[2] = {};
    const uint32_t cmd = arg(ctx, 0);
    if (cmd < 128 && !(seen[cmd >> 6] & (1ull << (cmd & 63))))
    {
        seen[cmd >> 6] |= 1ull << (cmd & 63);
        std::fprintf(stderr, "[snd] 989snd command 0x%02x has no hook (ignored)\n", cmd);
    }
    setReturnS32(ctx, 0);
}

// sceSifLoadModule: no IRX is loaded into the emulated IOP. The sound modules are redundant with native sound; the others (SIO2MAN,
// PADMAN, MCMAN, MCSERV) are too, because the EE side is already served by the runtime stubs (scePad* reads the keyboard and the
// pad script, sceMc* writes to host files, sceCd* reads the ISO). Verified on 2026-10-18: menu driven by the pad script through to
// the fight, and an AI vs AI fight, at 60 fps (docs/passos/FRONTEIRA.md). WOTM_IRX=1 brings back loading the non-sound IRX modules
// into the emulated IOP, but only in the test executable: the game executable (wotm, PS2X_HW_EMU=0) has had no emulated IOP since
// step 6 and ignores the variable.
void loadModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const char *path = reinterpret_cast<const char *>(rdram + (arg(ctx, 0) & PS2_RAM_MASK));
    std::string p(path, strnlen(path, 128));
    for (char &c : p) c = char(std::toupper(static_cast<unsigned char>(c)));
#if PS2X_HW_EMU
    static const bool irx = std::getenv("WOTM_IRX") != nullptr;
#else
    static const bool irx = [] {
        if (std::getenv("WOTM_IRX"))
            std::fprintf(stderr, "[iop] WOTM_IRX ignored: wotm.exe has no emulated IOP (use ps2EntryRunner)\n");
        return false;
    }();
#endif
    const bool sound = p.find("989SND") != std::string::npos || p.find("LIBSD") != std::string::npos || p.find("989ERR") != std::string::npos;
    if (!irx || sound)
    {
        std::fprintf(stderr, "[iop] %s not loaded (%s)\n", path, sound ? "native sound" : "runtime stubs");
        setReturnS32(ctx, 0x100);   // positive module id = success
        return;
    }
    g_origLoadModule(rdram, ctx, rt);
}
#undef SND_LOG
// The Shell effects bank (SND/SHELL_S.BNK), loaded only in the native engine and kept outside the game's gSoundBanks: the port's
// panel in the fight pause menu (wotm_mainmenu.inc) plays the menu sounds, and during a fight the game doesn't have this bank
// loaded. It's read from the disc (or from mods/) the first time and kept; the game never sees it or unloads it. Its sounds go to
// group 2, the group of the pause sounds (playPauseMenuSound, ambient bank): when paused, the game drops the master volume of
// groups 0 and 1 to zero (SoundManager::updatePauseAllSounds), and the whole Shell bank is in group 0.
constexpr int kPanelGroup = 2;
inline uint32_t panelShellBank()
{
    static uint32_t s_h = 0;
    static bool s_tried = false;
    if (!s_tried)
    {
        s_tried = true;
        const PS2Runtime::IoPaths &io = PS2Runtime::getIoPaths();
        std::vector<uint8_t> f;
        if (wotm::disc::readFile(io.cdRoot, io.cdImage.string(), "SND/SHELL_S.BNK", f))
            s_h = Engine::get().loadBankData(f, kPanelGroup);
        std::fprintf(stderr, "[snd] Shell bank for the pause panel: %s\n", s_h ? "loaded (SND/SHELL_S.BNK)" : "failed");
    }
    return s_h;
}
inline void playPanelSfx(int sound)
{
    if (const uint32_t h = panelShellBank())
    {
        const uint32_t v = Engine::get().play(h, sound, 0x400, 0, 0, 0);   // same as ShellSound::playShellSFXSound
        if (g_log)
            std::fprintf(stderr, "[snd] panel: Shell sound %d -> %u (group %d, master volume %#x)\n", sound, v, kPanelGroup,
                         Engine::get().masterVolume(kPanelGroup));
    }
}
// Plays the cry of monster `monster` (game index, type >> 5) for the narrator (MONSTER CRY option, wotm_narrator.inc): the sound
// from MonsterSound::playSignatureSound (the one in the fight's intro cutscene), from the monster's own bank (the one loaded by
// SoundManager::loadMonsterBank; Final_s.bnk is the final stage's bank, loaded by loadRTSoundBanks). Costumes that have a different
// sound in the game (Preytor 1, Agamo 3) use costume 0's. One bank at a time, in group 0 (effects: the menu's master volume);
// returns false when there's no cry (Goliath Prime, 13, has none). `own`: a custom's own .BNK (the type bank's sound numbers) in place
// of the disc's.
inline bool playMonsterCry(int monster, const std::filesystem::path &own = {})
{
    struct Cry { const char *bank; int sound; };
    static const Cry kCry[16] = {{nullptr, 0},       {"SND/APE_S.BNK", 0},    {"SND/ROBOT_S.BNK", 4},   {"SND/LIZARD_S.BNK", 2},
                                 {"SND/SHOGUN_S.BNK", 7}, {"SND/MANTIS_S.BNK", 5}, {nullptr, 0},           {"SND/ENERGY_S.BNK", 0},
                                 {"SND/LAVA_S.BNK", 6},  {"SND/DRAGON_S.BNK", 4}, {"SND/ROKMAN_S.BNK", 0}, {"SND/ALIEN_S.BNK", 6},
                                 {nullptr, 0},       {nullptr, 0},            {"SND/FINAL_S.BNK", 8},   {"SND/FINAL_S.BNK", 0x11}};
    if (monster < 0 || monster >= 16 || !kCry[monster].bank)
        return false;
    const Cry &c = kCry[monster];
    const std::string file = own.empty() ? std::string(c.bank) : own.string();
    if (g_cryFile != file)
    {
        dropCryBank();   // cuts off the previous cry
        std::vector<uint8_t> f;
        if (own.empty())
        {
            const PS2Runtime::IoPaths &io = PS2Runtime::getIoPaths();
            wotm::disc::readFile(io.cdRoot, io.cdImage.string(), c.bank, f);
        }
        else if (std::ifstream in(own, std::ios::binary); in)
            f.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (!f.empty())
            g_cryBank = Engine::get().loadBankData(f, 0);
        if (!g_cryBank)
        {
            std::fprintf(stderr, "[narrador] cry: bank %s failed to load\n", file.c_str());
            return false;
        }
        g_cryFile = file;
    }
    const uint32_t v = Engine::get().play(g_cryBank, c.sound, 0x400, 0, 0, 0);
    std::fprintf(stderr, "[narrador] cry for monster %d: sound %d from %s%s\n", monster, c.sound, file.c_str(), v ? "" : " (did not play)");
    return v != 0;
}

// A custom's own sound bank (a .BNK in its "files", with the type bank's sound numbers; MODS.md, "Custom monsters"). A monster's
// sounds play from gSoundBanks[<type> - 1] (BANK_MECH for Goliath, BANK_FINAL for Jelly and the final form), and whoever plays them
// knows which Monster it is: MonsterSound (this +0xC), the projectile's WeaponSound (this = Weapon +0x64, owner by id at +0x120) and
// Preytor's bug's SuckerBugSound (this = HomingBug +0x14, owner at +0xB0). The hooks put the custom's bank in the type's entry during
// the call (wotm::snd::BankSwaps), and a game Monster of the same type called inside it sees the game's again. A GENAM* bank in the
// folder goes into BANK_AMBIENT the same way (sprint, ram, drag...). The banks live in the native engine only, loaded once and kept as
// mod banks (Engine::loadModBank: in the port's bank slots, at most kHostBanks with the pause panel's and the narrator's, but the
// sounds the game plays from them are game state, in every snapshot); the low
// resolution _LS banks have the same sound numbers as the _S ones, so one bank serves fights of 3 and 4 too.
}   // namespace wotm_snd_hooks
const wotm::mods::Custom *wotmCustomOwnFiles(uint8_t *rdram, uint32_t monster);   // wotm_overrides.cpp (wotm_custom.inc)
namespace wotm_snd_hooks
{
constexpr uint32_t kMsMonster = 0xC, kWeaponSound = 0x64, kWeaponOwner = 0x120, kBugSound = 0x14, kBugOwner = 0xB0;
constexpr uint32_t kTypeBits = 0x14, kMonsterId = 0x20;
constexpr uint32_t kTakeHit = wotm::fn::playTakeHit__12MonsterSoundP7Monster;
constexpr int kAmbientSlot = 21;      // BANK_AMBIENT: GenAmb_s.bnk (GenAm_ls.bnk in fights of 3 and 4, same sound numbers)
static uint32_t g_ownBankTypes = 0;   // a bit per game type with a custom that has its own bank
static bool g_ambientBanks = false;   // some custom has its own common bank
static bool g_specialBanks = false;   // some custom has its borrowed special's own bank
static wotm::snd::BankSwaps g_swaps;
uint32_t loadOwnBank(const wotm::mods::Custom &cu, const std::filesystem::path &file, const char *what)
{
    static std::map<std::string, uint32_t> s_banks;   // file -> handle (0 = did not load)
    const std::string key = file.string();
    if (auto it = s_banks.find(key); it != s_banks.end())
        return it->second;
    std::vector<uint8_t> f;
    if (std::ifstream in(file, std::ios::binary); in)
        f.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    const uint32_t h = f.empty() ? 0u : Engine::get().loadModBank(f);   // the game plays it: its sounds are game state
    std::fprintf(stderr, "[snd] %s: %s %s %s %#x\n", cu.id.c_str(), what, file.filename().string().c_str(),
                 h ? "as handle" : "did NOT load (the game's stays)", h);
    return s_banks[key] = h;
}
uint32_t ownBank(const wotm::mods::Custom &cu) { return loadOwnBank(cu, cu.bank, "own sound bank"); }
uint32_t ambientBank(const wotm::mods::Custom &cu) { return loadOwnBank(cu, cu.ambientBank, "own common bank"); }
uint32_t specialBank(const wotm::mods::Custom &cu) { return loadOwnBank(cu, cu.specialBank, "special's bank"); }
// The customs' banks, loaded ahead (when the game loads one of its banks, between screens) so a fight's first sound never waits. In
// Registry::ownBanks order, the same on every PC: a mod bank's handle is its place in that order (Engine::loadModBank).
static_assert(wotm::mods::kMaxOwnBanks == wotm::snd::kModBanks, "the registry refuses the banks the engine has no room for");
void preloadOwnBanks()
{
    static bool s_done = false;
    if (s_done)
        return;
    s_done = true;
    for (const wotm::mods::OwnBank &b : wotm::mods::Registry::get().ownBanks())
    {
        const wotm::mods::Custom &cu = *b.custom;
        if (b.kind == wotm::mods::OwnBank::Common && ambientBank(cu))
            g_ambientBanks = true;
        else if (b.kind == wotm::mods::OwnBank::Sound && wotm::snd::monsterBankSlot(uint32_t(cu.type)) >= 0 && ownBank(cu))
            g_ownBankTypes |= 1u << cu.type;
        else if (b.kind == wotm::mods::OwnBank::Special && wotm::snd::monsterBankSlot(uint32_t(cu.special)) >= 0 && specialBank(cu))
            g_specialBanks = true;
    }
}
// The borrowed special's bank of custom m (Custom::specialBank) into the special's owner's entry: the special plays its sounds from
// that type's bank, which is only loaded with that monster in the fight
bool swapSpecialBankFor(uint8_t *rdram, uint32_t m, wotm::snd::BankSwaps::Swap &s)
{
    if (!m || !g_specialBanks)
        return false;
    const wotm::mods::Custom *cu = wotmCustomOwnFiles(rdram, m);
    const int slot = cu && !cu->specialBank.empty() ? wotm::snd::monsterBankSlot(uint32_t(cu->special)) : -1;
    const uint32_t want = slot >= 0 ? specialBank(*cu) : 0u;
    return want && g_swaps.swap(rdram, wotm::sym::gSoundBanks, slot, want, s);
}
// Monster m's own bank into its type's entry, or the game's back inside another's swap
bool swapBankFor(uint8_t *rdram, uint32_t m, wotm::snd::BankSwaps::Swap &s)
{
    if (!m || !g_ownBankTypes)
        return false;
    const uint32_t type = FAST_READ32(m + kTypeBits) >> 5;
    const int slot = type < 32 && (g_ownBankTypes >> type & 1u) ? wotm::snd::monsterBankSlot(type) : -1;
    if (slot < 0)
        return false;
    const wotm::mods::Custom *cu = wotmCustomOwnFiles(rdram, m);
    return g_swaps.swap(rdram, wotm::sym::gSoundBanks, slot, cu && !cu->bank.empty() ? ownBank(*cu) : 0u, s);
}
bool swapAmbientBankFor(uint8_t *rdram, uint32_t m, wotm::snd::BankSwaps::Swap &s)
{
    if (!m || !g_ambientBanks)
        return false;
    const wotm::mods::Custom *cu = wotmCustomOwnFiles(rdram, m);
    return g_swaps.swap(rdram, wotm::sym::gSoundBanks, kAmbientSlot, cu && !cu->ambientBank.empty() ? ambientBank(*cu) : 0u, s);
}
// The fight Monster with this id: every m_monsters entry (30 in a past-16 fight, through wotm::bigfight's table)
uint32_t monsterById(uint8_t *rdram, uint32_t id)
{
    namespace bf = wotm::bigfight;
    const uint32_t n = g_wotmSlotsPast16 ? bf::kMaxSlots : bf::kRetailSlots;
    for (uint32_t i = 0; i < n; ++i)
        if (const uint32_t m = FAST_READ32(bf::monsterEntryAddr(wotm::sym::shellGame, i)); m && FAST_READ32(m + kMonsterId) == id)
            return m;
    return 0;
}
enum SoundOwner { kOwnerMonsterSound, kOwnerWeapon, kOwnerBug };
template <uint32_t A>
PS2Runtime::RecompiledFunction g_soundOrig = nullptr;
template <uint32_t A, int Owner>
void ownBankHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    if (ctx->pc != A || (!g_ownBankTypes && !g_ambientBanks && !g_specialBanks))
    {
        g_soundOrig<A>(rdram, ctx, rt);
        return;
    }
    const uint32_t self = arg(ctx, 0);
    uint32_t m = 0, attacker = 0;
    if constexpr (Owner == kOwnerMonsterSound)
    {
        m = FAST_READ32(self + kMsMonster);
        // Preytor's and Magmo's hit impact plays from the attacker's bank (this is the one hit)
        if (A == kTakeHit && arg(ctx, 1))
        {
            const uint32_t t = FAST_READ32(arg(ctx, 1) + kTypeBits);
            attacker = t == 0xA0u || t == 0x100u ? arg(ctx, 1) : 0u;
        }
    }
    else if constexpr (Owner == kOwnerWeapon)
        m = monsterById(rdram, FAST_READ32(self - kWeaponSound + kWeaponOwner));
    else
        m = FAST_READ32(self - kBugSound + kBugOwner);
    wotm::snd::BankSwaps::Swap s1, s2, s3, s4;
    const bool a = swapBankFor(rdram, m, s1), b = swapBankFor(rdram, attacker, s2), c = swapAmbientBankFor(rdram, m, s3),
               d = swapSpecialBankFor(rdram, m, s4);
    if (!a && !b && !c && !d)
    {
        g_soundOrig<A>(rdram, ctx, rt);
        return;
    }
    const uint32_t ra = getRegU32(ctx, 31);
    g_soundOrig<A>(rdram, ctx, rt);
    wotmFinishGuestCall(rdram, ctx, rt, ra);   // the swap holds to the end, even with the function paused midway
    g_swaps.unswap(rdram, wotm::sym::gSoundBanks, s4);
    g_swaps.unswap(rdram, wotm::sym::gSoundBanks, s3);
    g_swaps.unswap(rdram, wotm::sym::gSoundBanks, s2);
    g_swaps.unswap(rdram, wotm::sym::gSoundBanks, s1);
}
template <uint32_t A, int Owner>
void hookOwnBank(PS2Runtime &runtime)
{
    if ((g_soundOrig<A> = runtime.lookupFunction(A)))
        runtime.registerFunction(A, &ownBankHook<A, Owner>);
}
void installOwnBankHooks(PS2Runtime &runtime)
{
    using namespace wotm::fn;
    // MonsterSound's functions that play or stop sounds (all but the constructor, init and the terminate* ones)
#define WOTM_MS(f) hookOwnBank<f, kOwnerMonsterSound>(runtime)
    WOTM_MS(play206Sound__12MonsterSound); WOTM_MS(playAlienRaygunDrawSound__12MonsterSound);
    WOTM_MS(playAssBossWeaponDrawSound__12MonsterSound); WOTM_MS(playBatWhooshSound__12MonsterSound);
    WOTM_MS(playBodyImpactSound__12MonsterSound); WOTM_MS(playButtSlamSound__12MonsterSound); WOTM_MS(playCloakingSound__12MonsterSound);
    WOTM_MS(playCounterAttackSound__12MonsterSound); WOTM_MS(playCrowdControlSound__12MonsterSound); WOTM_MS(playDeathSound__12MonsterSoundi);
    WOTM_MS(playEnterCounterBlockSound__12MonsterSound); WOTM_MS(playFootstepSound__12MonsterSound);
    WOTM_MS(playGeneratorTazerSound__12MonsterSound); WOTM_MS(playGrappleAttackSound__12MonsterSound);
    WOTM_MS(playGrapplePickupSound__12MonsterSound); WOTM_MS(playGrappleSwing__12MonsterSoundi); WOTM_MS(playGrappleThrowSound__12MonsterSound);
    WOTM_MS(playImpalerRemoveSound__12MonsterSound); WOTM_MS(playJellyTazerOneShot__12MonsterSound); WOTM_MS(playJumpSound__12MonsterSound);
    WOTM_MS(playLandingSound__12MonsterSound); WOTM_MS(playLavaSpecialInhale__12MonsterSound); WOTM_MS(playObjectThrowSound__12MonsterSound);
    WOTM_MS(playPedSquishSound__12MonsterSound); WOTM_MS(playPickupSound__12MonsterSound); WOTM_MS(playPunchSound__12MonsterSound);
    WOTM_MS(playRamSound__12MonsterSound); WOTM_MS(playRoboJetOneShot__12MonsterSound); WOTM_MS(playRobotHeadSound__12MonsterSound);
    WOTM_MS(playRockmanSpecialBounce__12MonsterSoundP8_fvector); WOTM_MS(playRockmanSpecialExplode__12MonsterSoundP8_fvector);
    WOTM_MS(playRockmanSpecialLaunch__12MonsterSound); WOTM_MS(playScrape__12MonsterSound); WOTM_MS(playShockedSound__12MonsterSound);
    WOTM_MS(playShogunSpecialImpactSound__12MonsterSound); WOTM_MS(playShogunSpecialOneShot__12MonsterSound);
    WOTM_MS(playSignatureSound__12MonsterSound); WOTM_MS(playSonicRoarSound__12MonsterSound); WOTM_MS(playSoundFromAnimation__12MonsterSoundf);
    WOTM_MS(playStompAttackSound__12MonsterSound); WOTM_MS(playSuckerBugLaunch__12MonsterSound); WOTM_MS(playSwing__12MonsterSoundii);
    WOTM_MS(playTakeBatHitSound__12MonsterSound); WOTM_MS(playTakeHitSound__12MonsterSound); WOTM_MS(playTakeHit__12MonsterSoundP7Monster);
    WOTM_MS(playTauntSound__12MonsterSound); WOTM_MS(playVictorySound__12MonsterSoundi); WOTM_MS(playWaterFootstepSound__12MonsterSound);
    WOTM_MS(playWaterSplashSound__12MonsterSound); WOTM_MS(playWingFlap__12MonsterSound);
    WOTM_MS(updateAlienSound__12MonsterSound); WOTM_MS(updateAlienSpecial__12MonsterSoundi); WOTM_MS(updateAssBossRotorSound__12MonsterSound);
    WOTM_MS(updateAssBossSpinSound__12MonsterSound); WOTM_MS(updateClimbingSound__12MonsterSound11MonsterAnim);
    WOTM_MS(updateDashSound__12MonsterSound); WOTM_MS(updateElectricShockSound__12MonsterSound); WOTM_MS(updateEvilEye__12MonsterSound);
    WOTM_MS(updateFireBreath__12MonsterSound); WOTM_MS(updateFlightGlideSound__12MonsterSoundi);
    WOTM_MS(updateGeneralMonsterSounds__12MonsterSound); WOTM_MS(updateJellyTazer__12MonsterSound); WOTM_MS(updateLavaSound__12MonsterSound);
    WOTM_MS(updateLavaSpecialInhaleChargeup__12MonsterSound); WOTM_MS(updateMantisSound__12MonsterSound);
    WOTM_MS(updateMonsterCinemaSound__12MonsterSound); WOTM_MS(updateMonsterSound__12MonsterSound); WOTM_MS(updateOgreSound__12MonsterSound);
    WOTM_MS(updateRobotReticleSound__12MonsterSound); WOTM_MS(updateRobotSound__12MonsterSound); WOTM_MS(updateShogunSound__12MonsterSound);
    WOTM_MS(updateShogunSpecialSound__12MonsterSound); WOTM_MS(updateSpiderMagnoSpecial__12MonsterSound);
    WOTM_MS(updateZapAttackSound__12MonsterSoundiP7Monster);
#undef WOTM_MS
    hookOwnBank<playWeaponLaunchSound__11WeaponSoundP8_fvectori, kOwnerWeapon>(runtime);
    hookOwnBank<playWeaponExplosion__11WeaponSoundP8_fvectorii, kOwnerWeapon>(runtime);
    hookOwnBank<playRockSpecialImpact__11WeaponSoundP8_fvector, kOwnerWeapon>(runtime);
    hookOwnBank<updateWeaponSound__11WeaponSoundP6Weapon, kOwnerWeapon>(runtime);
    hookOwnBank<updateSuckerBugSound__14SuckerBugSoundP8_fvectori, kOwnerBug>(runtime);
}
} // namespace wotm_snd_hooks

void wotmSndInstall(PS2Runtime &runtime)
{
    using namespace wotm_snd_hooks;
    g_log = std::getenv("PS2X_SND_LOG") != nullptr;
    for (const char *name : {"WOTM_THIN_STREAM", "WOTM_THIN_SELFTEST"})
        if (const char *e = std::getenv(name); e && e[0] == '1')
            g_track = true;
    Engine::get().setReader(&readLsn);
    // deterministic mode (WOTM_FIXEDSTEP, netcode): the engine is mixed on the game thread, one frame at a time (wotmSoundFrame)
    if (const char *e = std::getenv("WOTM_FIXEDSTEP"); e && *e)
    {
        Engine::get().setFrameLocked(true);
        std::fprintf(stderr, "[snd] sound locked to the game frame (WOTM_FIXEDSTEP)\n");
    }
    struct H { uint32_t addr; PS2Runtime::RecompiledFunction fn; };
    // addresses from config/status.csv (lib989snd/snd)
    const H hooks[] = {
        {wotm::fn::snd_StartSoundSystem, hostLeaf<startSoundSystem>}, {wotm::fn::snd_FlushSoundCommands, hostLeaf<ret0> /* FlushSoundCommands */}, {wotm::fn::snd_StopSoundSystem, hostLeaf<stopSoundSystem>}, {wotm::fn::snd_GetTick, hostLeaf<getTick>},
        {wotm::fn::snd_BankLoadByLoc, hostLeaf<bankLoadByLoc>}, {wotm::fn::snd_BankLoadByLoc_CB, hostLeaf<bankLoadByLocCB>}, {wotm::fn::snd_ResolveBankXREFS, hostLeaf<ret0> /* ResolveBankXREFS */},
        {wotm::fn::snd_UnloadBank, hostLeaf<unloadBank>}, {wotm::fn::snd_UnloadBank_CB, hostLeaf<unloadBankCB>},
        {wotm::fn::snd_SetMasterVolume, hostLeaf<setMasterVolume>}, {wotm::fn::snd_GetMasterVolume, hostLeaf<getMasterVolume>}, {wotm::fn::snd_SetPlaybackMode, hostLeaf<setPlaybackMode>}, {wotm::fn::snd_SetGroupVoiceRange, hostLeaf<ret0> /* SetGroupVoiceRange */},
        {wotm::fn::snd_PlaySoundVolPanPMPB, hostLeaf<playSound>}, {wotm::fn::snd_PlaySoundVolPanPMPB_A, hostLeaf<playSound> /* _A */}, {wotm::fn::snd_PlaySoundVolPanPMPB_CB, hostLeaf<playSoundCB>},
        {wotm::fn::snd_StopSound, hostLeaf<stopSound>}, {wotm::fn::snd_PauseSound, hostLeaf<pauseSound>}, {wotm::fn::snd_ContinueSound, hostLeaf<continueSound>}, {wotm::fn::snd_StopAllSounds, hostLeaf<stopAllSounds>},
        {wotm::fn::snd_PauseAllSoundsInGroup, hostLeaf<pauseGroups>}, {wotm::fn::snd_ContinueAllSoundsInGroup, hostLeaf<continueGroups>}, {wotm::fn::snd_SoundIsStillPlaying, hostLeaf<isPlaying>}, {wotm::fn::snd_SoundIsStillPlaying_CB, hostLeaf<isPlayingCB>},
        {wotm::fn::snd_SetSoundVolPan, hostLeaf<setVolPan>}, {wotm::fn::snd_SetSoundPitchBend, hostLeaf<setPitchBend>}, {wotm::fn::snd_SetSoundPitchModifier, hostLeaf<setPitchMod>},
        {wotm::fn::snd_SetSoundParams, hostLeaf<setParams>}, {wotm::fn::snd_SetSoundParams_A, hostLeaf<setParams> /* _A */}, {wotm::fn::snd_SetSoundParams_CB, hostLeaf<setParamsCB>},
        {wotm::fn::snd_SendIOPCommandAndWait, hostLeaf<unhandledCommand> /* SendIOPCommandAndWait */}, {wotm::fn::snd_SendIOPCommandNoWait, hostLeaf<unhandledCommand> /* SendIOPCommandNoWait */},
        {wotm::fn::snd_InitVAGStreamingEx, hostLeaf<initVagStreaming>}, {wotm::fn::snd_StopVAGStream, hostLeaf<stopSound> /* StopVAGStream */}, {wotm::fn::snd_StopAllStreams, hostLeaf<stopAllStreams>},
        {wotm::fn::snd_CloseVAGStreaming, hostLeaf<stopAllStreams> /* CloseVAGStreaming */}, {wotm::fn::snd_PlayVAGStreamByLoc, hostLeaf<playStream>}, {wotm::fn::snd_PlayVAGStreamByLoc_A, hostLeaf<playStream> /* _A */},
        {wotm::fn::snd_PlayVAGStreamByLoc_CB, hostLeaf<playStreamCB>}, {wotm::fn::snd_PauseVAGStream, hostLeaf<pauseSound> /* PauseVAGStream */}, {wotm::fn::snd_ContinueVAGStream, hostLeaf<continueSound> /* ContinueVAGStream */},
        {wotm::fn::snd_IsVAGStreamBuffered, hostLeaf<ret1> /* IsVAGStreamBuffered */}, {wotm::fn::snd_IsVAGStreamBuffered_CB, hostLeaf<isStreamBufferedCB>},
        {wotm::fn::snd_SetReverbType, hostLeaf<ret0> /* SetReverbType */}, {wotm::fn::snd_SetReverbDepth, hostLeaf<ret0> /* SetReverbDepth */}, {wotm::fn::snd_SetReverbEx, hostLeaf<ret0> /* SetReverbEx */},
        {wotm::fn::snd_SRAMGetFreeMem, hostLeaf<sramFree>},
        {wotm::fn::snd_InitMovieSound, hostLeaf<ret0> /* InitMovieSound (movies have their own audio in wotm_fmv.hpp) */}, {wotm::fn::snd_ResetMovieSound, hostLeaf<ret0>}, {wotm::fn::snd_PauseMovieSound, hostLeaf<ret0>},
        {wotm::fn::snd_CloseMovieSound, hostLeaf<ret0>}, {wotm::fn::snd_StartMovieSound, hostLeaf<ret0>}, {wotm::fn::snd_GetTransStatus, hostLeaf<ret0> /* GetTransStatus */},
    };
    for (const H &h : hooks)
        runtime.registerFunction(h.addr, h.fn);
    if (g_track && (g_origMixVolPan = runtime.lookupFunction(wotm::fn::calcDualMonoMixVolPan__FP8_fvectoriiRiT3Pi)))
        runtime.registerFunction(wotm::fn::calcDualMonoMixVolPan__FP8_fvectoriiRiT3Pi, &mixVolPan);
    g_origLoadModule = runtime.lookupFunction(wotm::fn::sceSifLoadModule);   // sceSifLoadModule (runtime stub)
    if (g_origLoadModule)
        runtime.registerFunction(wotm::fn::sceSifLoadModule, hostLeaf<loadModule>);
    installOwnBankHooks(runtime);
    std::fprintf(stderr, "[snd] native sound: %zu 989snd functions replaced\n", sizeof hooks / sizeof hooks[0]);
}
// Game frame boundary in deterministic mode (wotm_sync.inc): the engine advances by `fields` fields; a resimulated frame (rollback) is
// mixed but not heard
void wotmSoundFrame(unsigned fields, bool output)
{
    auto &e = wotm::snd::Engine::get();
    e.advanceFrame(fields, output);
    static unsigned s_frames = 0;
    if (++s_frames % 1800 == 0)   // how full the engine's tables got (they have room to spare: wotm_snd.hpp kMaxSounds, kMaxVoices)
        std::fprintf(stderr, "[snd] tables: most sounds at once %u of %d, most voices %u of %d, %u refused\n", e.peakSounds(), wotm::snd::kMaxSounds,
                     e.peakVoices(), wotm::snd::kMaxVoices, e.refused());
}
// WOTM_SIMAB=snd: a frame no one hears is mixed all the same (true) or only advanced (false, the default)
void wotmSoundMixUnheard(bool on)
{
    wotm::snd::Engine::get().setMixUnheard(on);
}
// WOTM_SIMAB=sndstep: an unheard frame's voices advance one sample at a time (true) or in stretches (false, the default)
void wotmSoundUnheardBySample(bool on)
{
    wotm::snd::Engine::get().setUnheardBySample(on);
}
// WOTM_SND_BANKCHURN=<frame>: a check for rollback across sound bank changes. At that fight frame the engine loads one more copy of the
// bank the game loaded last, and 3 frames later unloads it. The game never holds its handle, so the fight plays on unchanged, but a
// state kept before the frame and restored after it must bring the banks back as they were (the redone frames run the same calls again)
void wotmSoundBankChurn(uint32_t frame)
{
    static const long at = [] { const char *e = std::getenv("WOTM_SND_BANKCHURN"); return e && *e ? std::atol(e) : -1L; }();
    static uint32_t extra = 0;
    if (at < 0)
        return;
    if (frame == uint32_t(at) && wotm_snd_hooks::g_lastBankLsn)
        extra = wotm::snd::Engine::get().loadBank(wotm_snd_hooks::g_lastBankLsn, 0);
    else if (frame == uint32_t(at) + 3u && extra)
        wotm::snd::Engine::get().unloadBank(extra);   // kept: a redone frame unloads it again
}
// Rollback (wotm_rollback.inc): the engine as a snapshot piece
wotm::rollback::Piece wotmSoundRollbackPiece() { return wotm::snd::Engine::get().rollbackPiece(); }
// The present (wotm_present.inc): a stage was drawn for the first time, so the music started with it may load
void wotmSoundStageOnScreen() { wotm::snd::Engine::get().stageOnScreen(); }
// Drop-in (wotm_dropin.inc): a joiner watching the stream first holds its music's download until it plays or stays on the stream
// (how many music loads it held)
size_t wotmSoundHoldMusic(bool on) { return wotm::snd::Engine::get().holdMusic(on); }
// Thin spectators (wotm_thin.inc): what the game has playing now, for the frame the copy sends (what ended since is taken out). The
// frame ends here: a placement computed in it serves no later call
const wotm::soundstream::State &wotmSoundLive()
{
    wotm_snd_hooks::g_lastPlace.newFrame();
    wotm_snd_hooks::g_live.prune([](uint32_t h) { return wotm::snd::Engine::get().playing(h); });
    return wotm_snd_hooks::g_live.state();
}
// A thin spectator: this engine brought to the copy's sounds of a frame; how many of them it plays
size_t wotmSoundFollow(const wotm::soundstream::State &s)
{
    static wotm::soundstream::Follower f;
    f.follow(wotm::snd::Engine::get(), s);
    return f.playing();
}
// and its own game's sounds stopped, when its game stops at the fight's first frame
void wotmSoundStopAll() { wotm::snd::Engine::get().stopAll(); }
// This PC's effects and music volume (AUDIO tab, WOTM_VOL_SFX / WOTM_VOL_MUSIC) into the engine; every presented frame (wotm_window.inc),
// so a panel change is heard at once. The engine only refreshes the playing sounds when a value changes.
void wotmApplyAudioSettings()
{
    namespace st = wotm::settings;
    auto &e = wotm::snd::Engine::get();
    static int s_logged[2] = {-1, -1};
    const int sfx = st::get(st::VolSfx), music = st::get(st::VolMusic);
    e.setPlayerVolume(0, sfx);
    e.setPlayerVolume(1, music);
    if (sfx != s_logged[0] || music != s_logged[1])
    {
        std::fprintf(stderr, "[audio] this PC: effects %d%%, music %d%% (AUDIO tab, WOTM_VOL_SFX / WOTM_VOL_MUSIC)\n", sfx, music);
        s_logged[0] = sfx, s_logged[1] = music;
    }
}
#else
void wotmSndInstall(PS2Runtime &)
{
    std::fprintf(stderr, "[snd] native sound off: native/wotm_snd.hpp is missing (WOTM_NATIVE_DIR)\n");
}
void wotmSoundFrame(unsigned, bool) {}
void wotmSoundMixUnheard(bool) {}
void wotmSoundUnheardBySample(bool) {}
void wotmSoundBankChurn(uint32_t) {}
#if __has_include("wotm_rollback.hpp")
#include "wotm_rollback.hpp"
wotm::rollback::Piece wotmSoundRollbackPiece() { return {"sound engine", [](wotm::rollback::Writer &) {}, [](wotm::rollback::Reader &) {}}; }
#endif
void wotmSoundStageOnScreen() {}
size_t wotmSoundHoldMusic(bool) { return 0; }
void wotmApplyAudioSettings() {}
#if __has_include("wotm_soundstream.hpp")
#include "wotm_soundstream.hpp"
const wotm::soundstream::State &wotmSoundLive()
{
    static const wotm::soundstream::State none;
    return none;
}
size_t wotmSoundFollow(const wotm::soundstream::State &) { return 0; }
void wotmSoundStopAll() {}
#endif
#endif
