// ABOUTME: Level patches, runtime side: at the stage's dbInitDb entry, reads mods/<mod>/levels/<STAGE>.json and applies it to the
// ABOUTME: stage image (native/wotm_levelpatch.cpp), with its new nodes in the arena. Included by wotm_overrides.cpp before wotm_stagemap.inc.
//
// MODS.md, "Level patches". wotm_stagemap.inc's dbInitDb tap calls applyFor() on the stage's own dbInitDb (after a LoadLevelDB,
// not the shell's or the load screen's): the image at 0xA00000 is inflated and relocated, and nothing is registered yet
// (Destructibles, Interactives, Pickups, emitters and the collision grid copy what they find in the walk that follows).
// - The file is <mod>/levels/<STAGE>.json of the mods the registry scanned at boot (Registry::modNames(), name order: the last mod
//   with the file wins, as for every mod file; names compared without case), read at every load of the stage, so a patch saved by
//   the level editor applies at the next load. The mods digest covers it, so every PC of a network match and the server's copy read
//   the same bytes. It is looked up by path, not through Registry::find: in the browser's OPFS folder the registry's file scan
//   finds no files (fs::relative gives an empty path there), while the digest and this lookup see them.
// - The arena (wotm_levelpatch.hpp kArena, 4 MB under the big-fight page) is at the same address in every build. A load whose files
//   reach it (a fight with many monsters) gets no patch, with a line; nothing is written then. With the big-map gate active
//   (g_wotmBigMap, wotm_bigmap.inc: the 128 MB server copy) the patch takes the big arena instead (kBigArena, 16 MB above the 64 MB
//   layout, under the super map tables; spilled files stop under it), the 2048 Interactives of the moved table, and cuts the moved
//   path nets and writes the moved texInfo (docs/investigacoes/2026-12-16/supermap-phase2-arena/README.md).
// - A stage with a level patch skips the map creator's stage.json map for that load (wotm_stagemap.inc), with a line.
// - The traffic and pedestrian nets (PathNet::fodder and ::ped) are ready before LoadLevelFiles and nobody points into them yet:
//   the patch cuts them around each moved, turned or copied collision box.
// - arenaBase() is the arena of the last load, arenaTop() the end of what its patch wrote (arenaBase() when it wrote nothing): the
//   rollback snapshot and the network state hash cover [arenaBase, arenaTop) (wotm_rollback.inc upperRamRanges).
// WOTM_LEVELPATCH=0 turns patches off; =2 also logs each collision path redone and "no patch" for every stage load.
// WOTM_LEVELPATCH_SHALLOW=1: shallow copies (diagnostic). WOTM_LEVELPATCH_DUMP=<path>: after a patch, the image to <path> and the
// arena to <path>.arena.
#include "wotm_levelpatch.hpp"
#include "wotm_levelsig.hpp"
#include <atomic>
#include <fstream>
#include <mutex>

extern std::atomic<bool> g_wotmLevelReloadKey;   // wotm_levelreload.inc: F10 reload key, cleared at stage load

namespace wotm_levelpatch
{
namespace lp = wotm::levelpatch;

int g_verbose = -1;            // WOTM_LEVELPATCH, read once
bool g_shallow = false;
uint32_t g_arena = lp::kArena, g_arenaTop = lp::kArena;   // the last load's arena (lp::arenaFor) and the end of what its patch wrote
std::string g_lastPatched;     // the stage whose last load had a patch: "no patch" is logged for it (or for every stage with =2)
std::string g_lastStage;       // stage name of the last load (wotm_levelreload.inc)
std::atomic<unsigned> g_loads{0}, g_applied{0};   // stage loads and applied patches (mesh cache key + reload staleness)
std::atomic<bool> g_patched{false};               // true while the currently loaded stage has an applied level patch
std::string stageName() { return g_lastStage; }
// The last patched load, for the scene objects check at its fight's first frame (checkSceneObjects)
struct SceneCheck { std::string stage, mod; int64_t pickupsAdded = 0; bool pending = false; };
SceneCheck g_sceneCheck;
struct PropPng { std::string host, mod, rel; };
std::mutex g_propTexMu;
std::map<uint32_t, PropPng> g_propTex;   // own textures of the current load's props (wotmPropTexture, read on the window thread)

void clearPropTex()
{
    const std::lock_guard<std::mutex> lk(g_propTexMu);
    g_propTex.clear();
}

bool readHostFile(const std::filesystem::path &p, std::vector<uint8_t> &out)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return in.good() || in.eof();
}

void readEnv()
{
    if (g_verbose >= 0)
        return;
    const char *e = std::getenv("WOTM_LEVELPATCH");
    g_verbose = e && *e ? std::atoi(e) : 1;
    const char *s = std::getenv("WOTM_LEVELPATCH_SHALLOW");
    g_shallow = s && std::atoi(s) > 0;
    if (g_verbose <= 0)
        std::fprintf(stderr, "[levels] level patches off (WOTM_LEVELPATCH=0)\n");
}

uint32_t arenaTop() { return g_arenaTop; }
uint32_t arenaBase() { return g_arena; }
// the last stage load's signature (wotm_levelsig.hpp), taken right after its level patch (or where it would go): the server's copy sends
// it with each streamed frame and a thin client compares it with its own (wotm_thin.inc). 0 before the first stage load
std::atomic<uint64_t> g_levelSig{0};
uint64_t levelSignature() { return g_levelSig.load(); }

// The child of `dir` named `name` without regard to case, a folder or a regular file as `folder` says (empty when there is none).
// Two that differ only in case (a case-sensitive file system: Linux, the browser's) give the greatest name, so every PC picks the same
// one whatever order its file system lists them in.
std::filesystem::path childNoCase(const std::filesystem::path &dir, const std::string &name, bool folder)
{
    std::error_code ec;
    std::filesystem::path best;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code tec;
        if (wotm::mods::Registry::key(it->path().filename().string()) != wotm::mods::Registry::key(name) ||
            !(folder ? it->is_directory(tec) : it->is_regular_file(tec)))
            continue;
        if (best.empty() || it->path().filename().string() > best.filename().string())
            best = it->path();
    }
    return best;
}

// The big map's settings of a parsed patch (wotm::levelpatch::stageInfo), with a line per value left out and one with the result;
// false when the patch has neither "bigMap" nor "view"
bool readInfo(const std::string &stage, const std::string &mod, const wotm::json::Value &v, wotm::levelpatch::StageInfo &info)
{
    std::vector<std::string> why;
    if (!wotm::levelpatch::stageInfo(v, info, why))
        return false;
    for (const std::string &w : why)
        std::fprintf(stderr, "[levels] LEVELS/%s.JSON (%s): %s; the stage's own value stays\n", stage.c_str(), mod.c_str(), w.c_str());
    std::fprintf(stderr, "[levels] %s stage info (%s): bigMap %d, farClip %g, fog %g..%g, fogMaxVal %g (0: the stage's)\n", stage.c_str(),
                 mod.c_str(), info.bigMap ? 1 : 0, info.farClip, info.fogMin, info.fogMax, info.fogMaxVal);
    return true;
}

// A stage load begins (LoadLevelDB) or the menus load: no arena and no prop PNGs until the next patch is applied
void resetArena() { g_arena = g_arenaTop = lp::kArena; g_patched.store(false); clearPropTex(); }

// <mod>/levels/<stage>.json of the last scanned mod that has one: its path and the mod's name. False when no mod has it.
bool findPatch(const std::string &stage, std::filesystem::path &host, std::string &mod)
{
    const wotm::mods::Registry &reg = wotm::mods::Registry::get();
    bool found = false;
    for (const std::string &m : reg.modNames())
    {
        const std::filesystem::path levels = childNoCase(reg.dir() / m, "levels", true);
        const std::filesystem::path f = levels.empty() ? levels : childNoCase(levels, stage + ".json", false);
        if (f.empty())
            continue;
        if (found)
            std::fprintf(stderr, "[levels] LEVELS/%s.JSON: %s beats %s\n", stage.c_str(), m.c_str(), mod.c_str());
        host = f, mod = m, found = true;
    }
    return found;
}

void dump(const uint8_t *rdram, uint32_t imageSize)
{
    const char *path = std::getenv("WOTM_LEVELPATCH_DUMP");
    if (!path || !*path)
        return;
    std::ofstream img(path, std::ios::binary), arena(std::string(path) + ".arena", std::ios::binary);
    img.write(reinterpret_cast<const char *>(rdram + lp::kBase), std::streamsize(imageSize));
    arena.write(reinterpret_cast<const char *>(rdram + g_arena), std::streamsize(g_arenaTop - g_arena));
    std::fprintf(stderr, img && arena ? "[levels] dump %s\n" : "[levels] dump %s failed\n", path);
}

// The stage's dbInitDb: applies LEVELS/<stage>.JSON when a mod has it. `loadEnd` is where the stage's files end (0: unknown);
// `imageSize` the inflated image's size (for the dump). True when a patch was applied (the map creator then stays out).
bool applyPatch(uint8_t *rdram, const std::string &stage, uint32_t loadEnd, uint32_t imageSize);
// The stage's dbInitDb: applyPatch, then the load's signature (every load, with a patch or without)
bool applyFor(uint8_t *rdram, const std::string &stage, uint32_t loadEnd, uint32_t imageSize)
{
    const bool applied = applyPatch(rdram, stage, loadEnd, imageSize);
    g_levelSig.store(wotm::levelsig::of(rdram, PS2_RAM_SIZE, g_arena, g_arenaTop));
    return applied;
}
bool applyPatch(uint8_t *rdram, const std::string &stage, uint32_t loadEnd, uint32_t imageSize)
{
    g_loads.fetch_add(1);
    g_wotmLevelReloadKey.store(false);
    g_patched.store(false);
    g_lastStage = stage;
    readEnv();
    g_arena = g_arenaTop = lp::arenaFor(g_wotmBigMap, PS2_RAM_SIZE).base;
    clearPropTex();
    if (g_verbose <= 0 || stage.empty())
        return false;
    const std::string rel = "LEVELS/" + stage + ".JSON";
    std::filesystem::path host;
    std::string mod;
    if (!findPatch(stage, host, mod))
    {
        if (g_verbose >= 2 || g_lastPatched == stage)
            std::fprintf(stderr, "[levels] %s: no patch\n", stage.c_str());
        g_lastPatched.clear();
        return false;
    }
    g_lastPatched = stage;
    std::ifstream in(host, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    wotm::json::Value v;
    std::string err;
    if (!in.good() && !in.eof())
    {
        std::fprintf(stderr, "[levels] %s (%s): cannot read %s, no patch\n", rel.c_str(), mod.c_str(), host.string().c_str());
        return false;
    }
    if (!wotm::json::parse(text, v, &err) || v.type != wotm::json::Value::Obj)
    {
        std::fprintf(stderr, "[levels] %s (%s): not valid JSON, no patch: %s\n", rel.c_str(), mod.c_str(), err.c_str());
        return false;
    }
    {   // a big-map patch, and this load is not on the big map (the match did not ask, WOTM_BIGMAP): the stock stage
        wotm::levelpatch::StageInfo info;
        std::vector<std::string> why;
        wotm::levelpatch::stageInfo(v, info, why);
        if (!wotm::levelpatch::appliesTo(info, g_wotmBigMap))
        {
            std::fprintf(stderr, "[levels] %s (%s): a big-map patch, and this match is not on the big map: the stock stage\n", rel.c_str(),
                         mod.c_str());
            return false;
        }
    }
    if (!loadEnd || loadEnd > g_arena)
    {
        std::fprintf(stderr, "[levels] %s (%s): %s (end 0x%07X, arena 0x%07X), no patch\n", rel.c_str(), mod.c_str(),
                     loadEnd ? "this load's files reach the level patch arena (too many monsters for a patched stage)"
                             : "fileStatus does not say where the load ends",
                     loadEnd, g_arena);
        return false;
    }
    lp::Options opt;
    opt.shallow = g_shallow;
    opt.pedReport = g_verbose >= 2;
    opt.bigMap = g_wotmBigMap;
    opt.ramSize = PS2_RAM_SIZE;
    const wotm::bigmap::PatchTargets tables = wotm::bigmap::patchTargets(g_wotmBigMap);   // the moved ones with the gate on
    opt.nets.fodder = tables.fodderNet;
    opt.nets.ped = tables.pedNet;
    const std::filesystem::path modDir = host.parent_path().parent_path();
    opt.props.stage = stage;
    if (const std::string al = wotm::mods::Registry::get().aliasOf("LVL/" + stage + ".NGP"); al.size() > 8 && al.rfind("LVL/", 0) == 0)
        opt.props.baseStage = al.substr(4, al.size() - 8);
    opt.props.modName = modDir.filename().string();
    opt.props.readFile = [modDir](const std::string &model, const std::string &file, std::vector<uint8_t> &out) {
        const std::filesystem::path pdir = childNoCase(modDir, "props", true);
        const std::filesystem::path dir = pdir.empty() ? pdir : childNoCase(pdir, model, true);
        const std::filesystem::path fp = dir.empty() ? dir : childNoCase(dir, file, false);
        return !fp.empty() && readHostFile(fp, out);
    };
    if (v.get("props"))
    {
        opt.props.texIds = lp::loadedTexIds(rdram);
        // Own texIds start past the largest loaded .TEX/.RTX id at stage dbInitDb; assumes no .TEX/.RTX loads later in the same stage.
        opt.props.nextOwnTex = lp::maxLoadedTexId(rdram) + 1;
        for (uint32_t b = 0; b < 15; ++b)
        {
            uint32_t cnt = 0, sz = 0;
            std::memcpy(&cnt, rdram + ((wotm::sym::texAllBins + 8 * b) & wotm::guestmem::kRamMask), 4);
            std::memcpy(&sz, rdram + ((wotm::sym::texAllBins + 8 * b + 4) & wotm::guestmem::kRamMask), 4);
            opt.props.bins[b] = {cnt, sz};
        }
        opt.props.texInfoAddr = tables.texInfo;
    }
    const lp::Result r = lp::apply(rdram, v, opt);
    if (!r.loaded)
    {
        std::fprintf(stderr, "[levels] %s: the stage image has no collision grid at 0x%X, no patch\n", stage.c_str(), lp::kBase);
        return false;
    }
    g_arenaTop = r.arenaTop;
    if (!r.ownTex.empty())
    {
        const std::filesystem::path pdir = childNoCase(modDir, "props", true);
        const std::lock_guard<std::mutex> lk(g_propTexMu);
        for (const lp::OwnTex &o : r.ownTex)
        {
            const std::filesystem::path dir = pdir.empty() ? pdir : childNoCase(pdir, o.model, true);
            const std::filesystem::path png = dir.empty() ? dir : childNoCase(dir, o.png, false);
            if (!png.empty())
                g_propTex[o.texId] = {png.string(), opt.props.modName, "props/" + o.model + "/" + o.png};
            else
                std::fprintf(stderr, "[levels]   props: %s without %s: keeping the game's %ux%u copy\n", o.model.c_str(), o.png.c_str(), o.w, o.h);
        }
    }
    std::string summary;
    for (const auto &[k, n] : r.stats)
        summary += (summary.empty() ? "" : ", ") + k + " " + std::to_string(n);
    std::fprintf(stderr, "[levels] %s <- %s (%s): %s\n", stage.c_str(), mod.c_str(), rel.c_str(), summary.empty() ? "nothing changed" : summary.c_str());
    for (const std::string &l : r.log)
        std::fprintf(stderr, "[levels]   %s\n", l.c_str());
    if (v.get("props"))
        std::fprintf(stderr, "[levels]   props: nextOwnTex %u (%zu stage .TEX ids)\n", opt.props.nextOwnTex, opt.props.texIds.size());
    if (r.stats.count("props"))
        std::fprintf(stderr, "[levels]   props: arena %u of %u bytes used; load ends at 0x%07X (%u KB below the arena)\n",
                     r.arenaTop - r.arena, lp::arenaFor(g_wotmBigMap, PS2_RAM_SIZE).end - r.arena, loadEnd,
                     loadEnd < r.arena ? (r.arena - loadEnd) / 1024 : 0);
    if (g_verbose >= 2)
        for (const std::string &l : r.pathLines)
            std::fprintf(stderr, "[levels]   %s\n", l.c_str());
    std::fprintf(stderr, "[levels]   before: %s\n[levels]   after: %s\n", r.before.c_str(), r.after.c_str());
    dump(rdram, imageSize);
    wotm::levelpatch::StageInfo info;   // the big map's settings, logged from the JSON read here (the gate's own read is infoFor's)
    readInfo(stage, mod, v, info);
    g_sceneCheck = {stage, mod, r.pickupsAdded, true};
    g_patched.store(true);
    g_applied.fetch_add(1);
    return true;
}

// The fight's first frame (rtMain(first), wotm_overrides.cpp) after a patched stage load: the scene objects left for the fight
// (CsPool's free list) and the monsters that got none, read only, and once per load a warning when too few remain
// (wotm::levelpatch::csRoomWarning). Nothing the game reads changes.
void checkSceneObjects(const uint8_t *rdram)
{
    if (!g_sceneCheck.pending || !g_patched.load())
        return;
    g_sceneCheck.pending = false;
    auto rd = [&](uint32_t a) { uint32_t v; std::memcpy(&v, rdram + (a & (PS2_RAM_SIZE - 1u)), 4); return v; };
    const uint32_t game = wotm::sym::shellGame, slots = std::min<uint32_t>(rd(game + 0x1203D4u), wotm::bigfight::kMaxSlots);   // TheGame::m_numSlots
    std::vector<uint32_t> entries;
    for (uint32_t i = 0; i < slots; ++i)
        entries.push_back(rd(wotm::bigfight::monsterEntryAddr(game, i)));
    const lp::FightMonsters f = lp::csMonsters(rdram, PS2_RAM_SIZE - 1u, entries);
    const int free = lp::csFree(rdram, PS2_RAM_SIZE - 1u, wotm::sym::x_6CsPool_m_inactiveList);
    const std::string w = lp::csRoomWarning(g_sceneCheck.stage, g_sceneCheck.mod, free, f.monsters, f.without, g_sceneCheck.pickupsAdded);
    if (!w.empty())
        std::fprintf(stderr, "[levels] %s\n", w.c_str());
}
} // namespace wotm_levelpatch

// Count of applied level patches: mixed into wotm_window.inc levelSignature() so F10 reload invalidates cached GPU meshes
unsigned wotmLevelPatchLoads() { return wotm_levelpatch::g_applied.load(); }
bool wotmLevelPatchActive() { return wotm_levelpatch::g_patched.load(); }

// wotm_levelpatch.hpp's infoFor: the big map's settings of a stage's patch, at match setup (before the stage loads)
const wotm::levelpatch::StageInfo *wotm::levelpatch::infoFor(const char *stage)
{
    static StageInfo info;
    std::string name = stage ? stage : "";
    for (char &c : name)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    std::filesystem::path host;
    std::string mod;
    if (name.empty() || !wotm_levelpatch::findPatch(name, host, mod))
        return nullptr;
    std::ifstream in(host, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    json::Value v;
    std::string err;
    if (!json::parse(text, v, &err) || v.type != json::Value::Obj)
    {
        std::fprintf(stderr, "[levels] LEVELS/%s.JSON (%s): not valid JSON, no stage info: %s\n", name.c_str(), mod.c_str(), err.c_str());
        return nullptr;
    }
    return wotm_levelpatch::readInfo(name, mod, v, info) ? &info : nullptr;
}

// Own-texture PNG of a prop in the current load: the native scene draws it in place of the game's CT32 copy (Scene::propTexture)
bool wotmPropTexture(uint32_t texId, std::string &host, std::string &mod, std::string &rel)
{
    const std::lock_guard<std::mutex> lk(wotm_levelpatch::g_propTexMu);
    const auto it = wotm_levelpatch::g_propTex.find(texId);
    if (it == wotm_levelpatch::g_propTex.end())
        return false;
    host = it->second.host, mod = it->second.mod, rel = it->second.rel;
    return true;
}
