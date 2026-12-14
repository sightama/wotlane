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
//   reach it (a fight with many monsters) gets no patch, with a line; nothing is written then.
// - A stage with a level patch skips the map creator's stage.json map for that load (wotm_stagemap.inc), with a line.
// - The traffic and pedestrian nets (PathNet::fodder and ::ped) are ready before LoadLevelFiles and nobody points into them yet:
//   the patch cuts them around each moved, turned or copied collision box.
// - arenaTop() is the end of what the last load's patch wrote (kArena when it wrote nothing): the rollback snapshot and the network
//   state hash cover [kArena, arenaTop) (wotm_rollback.inc upperRamRanges).
// WOTM_LEVELPATCH=0 turns patches off; =2 also logs each collision path redone and "no patch" for every stage load.
// WOTM_LEVELPATCH_SHALLOW=1: shallow copies (diagnostic). WOTM_LEVELPATCH_DUMP=<path>: after a patch, the image to <path> and the
// arena to <path>.arena.
#include "wotm_fileview.hpp"
#include "wotm_levelpatch.hpp"
#include <fstream>
#include <mutex>
#include <set>

namespace wotm_levelpatch
{
namespace lp = wotm::levelpatch;

int g_verbose = -1;            // WOTM_LEVELPATCH, read once
bool g_shallow = false;
uint32_t g_arenaTop = lp::kArena;
std::string g_lastPatched;     // the stage whose last load had a patch: "no patch" is logged for it (or for every stage with =2)
struct PropPng { std::string host, mod, rel; };
std::mutex g_propTexMu;
std::map<uint32_t, PropPng> g_propTex;   // own textures of the current load's props (wotmPropTexture, read on the window thread)

void clearPropTex()
{
    const std::lock_guard<std::mutex> lk(g_propTexMu);
    g_propTex.clear();
}

struct RawRam
{
    const uint8_t *p;
    uint8_t u8(uint32_t a) const { return p[a & wotm::guestmem::kRamMask]; }
    uint16_t u16(uint32_t a) const { uint16_t v; std::memcpy(&v, p + (a & wotm::guestmem::kRamMask), 2); return v; }
    uint32_t u32(uint32_t a) const { uint32_t v; std::memcpy(&v, p + (a & wotm::guestmem::kRamMask), 4); return v; }
};

// texIds of the loaded stage .TEX (file 0 in FileView): not relocated by texmRelocate, so the packet ids match the disc
std::vector<uint32_t> loadedTexIds(const RawRam &ram)
{
    std::set<uint32_t> ids;
    const wotm::FileView<RawRam> fv(ram);
    if (fv.count(0) < 1)
        return {};
    const uint32_t a = fv.addr(0, 0) & 0x0FFFFFFFu, b = fv.addr(0, 1) & 0x0FFFFFFFu;
    if (!a || b <= a || b - a > 0x1000000u || b > lp::kArenaEnd)
        return {};
    uint32_t off = a + 16 * ram.u32(a + 4);
    for (int n = 0; off + 16 <= b && n < 4096; ++n)
    {
        ids.insert(ram.u16(off + 8));
        const uint32_t size = ram.u32(off);
        if (!size)
            break;
        const uint32_t next = off + (size >> 2) * 16;
        if (next <= off)
            break;
        off = next;
    }
    return std::vector<uint32_t>(ids.begin(), ids.end());
}

// Largest texId across all loaded .TEX and .RTX files (FileView covers both retail 14-slot fileStatus and bigfight 32-slot tables)
uint32_t maxLoadedTexId(const RawRam &ram)
{
    const wotm::FileView<RawRam> fv(ram);
    uint32_t mx = 0;
    for (const int kind : {0, 2})
    {
        const int n = std::min(fv.count(kind), fv.slots());
        for (int i = 0; i < n; ++i)
        {
            const uint32_t a = fv.addr(kind, i) & 0x0FFFFFFFu, nx = fv.addr(kind, i + 1) & 0x0FFFFFFFu;
            if (!a || a + 16 > lp::kArenaEnd)
                continue;
            const uint32_t b = std::min<uint32_t>(nx > a && nx - a <= 0x1000000u ? nx : a + 0x1000000u, lp::kArenaEnd);
            uint32_t off = a + 16 * ram.u32(a + 4);
            for (int k = 0; off + 16 <= b && k < 4096; ++k)
            {
                mx = std::max<uint32_t>(mx, ram.u16(off + 8));
                const uint32_t size = ram.u32(off);
                if (!size)
                    break;
                const uint32_t next = off + (size >> 2) * 16;
                if (next <= off)
                    break;
                off = next;
            }
        }
    }
    return mx;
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
void resetArena() { g_arenaTop = lp::kArena; clearPropTex(); }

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
    arena.write(reinterpret_cast<const char *>(rdram + lp::kArena), std::streamsize(g_arenaTop - lp::kArena));
    std::fprintf(stderr, img && arena ? "[levels] dump %s\n" : "[levels] dump %s failed\n", path);
}

// The stage's dbInitDb: applies LEVELS/<stage>.JSON when a mod has it. `loadEnd` is where the stage's files end (0: unknown);
// `imageSize` the inflated image's size (for the dump). True when a patch was applied (the map creator then stays out).
bool applyFor(uint8_t *rdram, const std::string &stage, uint32_t loadEnd, uint32_t imageSize)
{
    readEnv();
    g_arenaTop = lp::kArena;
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
    if (!loadEnd || loadEnd > lp::kArena)
    {
        std::fprintf(stderr, "[levels] %s (%s): %s (end 0x%07X, arena 0x%07X), no patch\n", rel.c_str(), mod.c_str(),
                     loadEnd ? "this load's files reach the level patch arena (too many monsters for a patched stage)"
                             : "fileStatus does not say where the load ends",
                     loadEnd, lp::kArena);
        return false;
    }
    lp::Options opt;
    opt.shallow = g_shallow;
    opt.pedReport = g_verbose >= 2;
    opt.nets.fodder = wotm::sym::x_7PathNet_fodder;
    opt.nets.ped = wotm::sym::x_7PathNet_ped;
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
        const RawRam rram{rdram};
        opt.props.texIds = loadedTexIds(rram);
        opt.props.nextOwnTex = maxLoadedTexId(rram) + 1;
        for (uint32_t b = 0; b < 15; ++b)
            opt.props.bins[b] = {rram.u32(wotm::sym::texAllBins + 8 * b), rram.u32(wotm::sym::texAllBins + 8 * b + 4)};
        opt.props.texInfoAddr = wotm::sym::texInfo;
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
    if (r.stats.count("props"))
        std::fprintf(stderr, "[levels]   props: arena %u of %u bytes used; load ends at 0x%07X (%u KB below the arena)\n",
                     r.arenaTop - lp::kArena, lp::kArenaEnd - lp::kArena, loadEnd, loadEnd < lp::kArena ? (lp::kArena - loadEnd) / 1024 : 0);
    if (g_verbose >= 2)
        for (const std::string &l : r.pathLines)
            std::fprintf(stderr, "[levels]   %s\n", l.c_str());
    std::fprintf(stderr, "[levels]   before: %s\n[levels]   after: %s\n", r.before.c_str(), r.after.c_str());
    dump(rdram, imageSize);
    wotm::levelpatch::StageInfo info;   // the big map's settings, logged from the JSON read here (the gate's own read is infoFor's)
    readInfo(stage, mod, v, info);
    return true;
}
} // namespace wotm_levelpatch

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
