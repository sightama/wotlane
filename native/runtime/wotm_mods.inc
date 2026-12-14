// wotm_mods.inc: the mods/ folder (MODS.md; registry in native/wotm_mods.hpp). Included by wotm_overrides.cpp.
// Two hooks serve every file the game reads from disc:
// - fileCdSearchFile (src/common/file.cpp): stages, monsters, SHELL, sound banks, music and movies locate their file through it
//   (sector and size). When the file is in mods/, the original still runs (so the log can compare sizes) and the sceCdlFILE comes
//   back with the fake LSN and the mod's size.
// - sceCdRead (runtime stub): fileReadf/fileReada/fileReads and snd_StreamSafeCdRead read through it; the fake LSN is served from the mod.
// Native sound (wotm_snd.inc, readLsnRaw) reads banks and music by LSN and checks the registry before the disc.
// Mod file larger than the disc's: monsters (MON/*) and stage textures load back to back above 32 MB (high RAM), so they only
// push back what comes after; the level-load log (the "[wotm]" lines at the end of the load, wotm_overrides.cpp) shows the spare RAM
// and the texIds used. With WOTM_HIGHRAM=0, and for the other files (stage, SHELL, sound banks), the game loads into fixed-size regions
// and a larger file may overwrite what comes after (the log warns). WOTM_MODS=<folder> changes the folder (default: mods/ next to the
// ELF, otherwise the repo's); =0 turns mods off (no hooks). With mods on the hooks are installed even when the folder is empty or
// missing (a skin saved by the character creator registers after boot); with nothing registered they only call the original.
#include "wotm_mods.hpp"
#include <set>

namespace wotm_mods_hooks
{
using wotm::mods::Registry;

PS2Runtime::RecompiledFunction g_origSearch = nullptr, g_origCdRead = nullptr;

inline uint32_t rd32(const uint8_t *rdram, uint32_t a) { uint32_t v; std::memcpy(&v, rdram + (a & PS2_RAM_MASK), 4); return v; }
inline void wr32(uint8_t *rdram, uint32_t a, uint32_t v) { wotm::guestmem::copy(rdram, (a & PS2_RAM_MASK), &v, 4); }

// int fileCdSearchFile(sceCdlFILE *f, char *path); sceCdlFILE = {u32 lsn, u32 size, char name[16], u8 date[8]}
void searchFile(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const uint32_t fAddr = getRegU32(ctx, 4), pAddr = getRegU32(ctx, 5);
    const char *p = reinterpret_cast<const char *>(rdram + (pAddr & PS2_RAM_MASK));
    const std::string rel = Registry::keyFromGame(std::string(p, strnlen(p, 256)));
    const std::string target = Registry::get().aliasOf(rel);
    const bool stage = Registry::get().discAlias(rel);   // custom stage: base file, always from disc
    const wotm::mods::File *m = Registry::get().served(rel);
    if (target != rel)
    {
        // Mod costume without this file in the skin folder: looks up the base costume's ("LIZARD4" -> "LIZARD1"); custom stage:
        // looks up the base stage's ("MYCITY.NGP" -> "CENTRAL.NGP"), swapping the name in the game's own string during the call.
        const uint32_t sAddr = pAddr & PS2_RAM_MASK;
        const char *s = reinterpret_cast<const char *>(rdram + sAddr);
        const size_t len = strnlen(s, 256);
        const std::string orig(s, len + 1);
        const std::string from = rel.substr(rel.find_last_of('/') + 1), to = target.substr(target.find_last_of('/') + 1);
        std::string up(orig);
        for (char &c : up) c = char(std::toupper(static_cast<unsigned char>(c)));
        std::string saved = orig;
        const size_t toStem = std::min(to.find('.'), to.size());
        if (const size_t at = up.find(from); at != std::string::npos && (to.size() <= from.size() || (stage && toStem <= 8)))
        {
            const std::string repl = orig.substr(0, at) + to + orig.substr(at + from.size());
            if (repl.size() > len && sAddr + repl.size() + 1 <= PS2_RAM_SIZE)
                saved.assign(s, repl.size() + 1);
            if (sAddr + repl.size() + 1 <= PS2_RAM_SIZE)
                wotm::guestmem::copy(rdram, sAddr, repl.c_str(), repl.size() + 1);
        }
        g_origSearch(rdram, ctx, rt);
        wotm::guestmem::copy(rdram, sAddr, saved.data(), saved.size());
        static std::set<std::string> logged;
        if (logged.insert(rel).second)
            std::fprintf(stderr, "[mods] %s = %s (%s)%s\n", rel.c_str(), target.c_str(),
                         stage ? "custom stage: base stage file" : "skin: base costume's file", getRegU32(ctx, 2) ? "" : " NOT FOUND");
    }
    else
        g_origSearch(rdram, ctx, rt);
    if (!m)
        return;
    const bool onDisc = getRegU32(ctx, 2) != 0;
    const uint32_t discSize = onDisc ? rd32(rdram, fAddr + 4) : 0;
    const uint32_t cap = wotm::mods::fixedCap(m->rel);
    const uint64_t served = cap && m->size > cap ? cap : m->size;   // fixed-size format: serve only what fits the game's buffer
    wr32(rdram, fAddr + 0, m->lsn);
    wr32(rdram, fAddr + 4, uint32_t(served));
    if (!onDisc)   // new file: the sceCdlFILE name comes from the mod (the original found nothing to copy)
    {
        std::string base = m->rel.substr(m->rel.find_last_of('/') + 1);
        base.resize(std::min<size_t>(base.size(), 15));
        wotm::guestmem::fill(rdram, ((fAddr + 8) & PS2_RAM_MASK), 0, 16 + 8);
        wotm::guestmem::copy(rdram, ((fAddr + 8) & PS2_RAM_MASK), base.data(), base.size());
    }
    setReturnS32(ctx, 1);
    if (!m->logged)
    {
        m->logged = true;
        if (!onDisc)
            std::fprintf(stderr, "[mods] %s <- %s (%llu bytes; new file, not on the disc)\n", m->rel.c_str(), m->mod.c_str(),
                         (unsigned long long)m->size);
        else
            std::fprintf(stderr, "[mods] %s <- %s (%llu bytes; disc %u)%s\n", m->rel.c_str(), m->mod.c_str(), (unsigned long long)m->size,
                         discSize, m->size <= discSize ? ""
                                   : served < m->size ? ""
                                   : m->rel.rfind("MON/", 0) == 0 ? " (larger than the disc's: check the spare RAM in the level-load log)"
                                                                   : " WARNING: larger than the disc's, may overwrite what the game loads after it");
        if (served < m->size)
            std::fprintf(stderr, "[mods] %s: WARNING: fixed-size format, game reads only the first %u bytes (mod has %llu)\n",
                         m->rel.c_str(), cap, (unsigned long long)m->size);
    }
}

// int sceCdRead(u32 lsn, u32 sectors, void *buf, sceCdRMode *mode)
void cdRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
{
    const uint32_t lsn = getRegU32(ctx, 4);
    if (!Registry::isModLsn(lsn))
    {
        g_origCdRead(rdram, ctx, rt);
        return;
    }
    const uint32_t sectors = getRegU32(ctx, 5), offset = getRegU32(ctx, 6) & PS2_RAM_MASK;
    const size_t bytes = size_t(std::min<uint64_t>(uint64_t(sectors) * 2048, uint64_t(PS2_RAM_SIZE) - offset));
    wotm::guestmem::markWritten(offset, bytes);   // Registry::read writes the sectors straight into guest RAM
    if (!Registry::get().read(lsn, sectors, rdram + offset, bytes))
    {
        static int warned = 0;
        if (warned++ < 16)
            std::fprintf(stderr, "[mods] sceCdRead: LSN %#x (%u sectors) doesn't belong to any mod file; returning zeros\n", lsn, sectors);
        wotm::guestmem::fill(rdram, offset, 0, bytes);
    }
    setReturnS32(ctx, 1);   // the stub also reads synchronously: sceCdSync returns "done"
}
} // namespace wotm_mods_hooks

void wotmModsInstall(PS2Runtime &runtime, const std::string &elfPath)
{
    using namespace wotm_mods_hooks;
    namespace fs = std::filesystem;
    fs::path dir;
    if (const char *e = std::getenv("WOTM_MODS"))
    {
        if (std::strcmp(e, "0") == 0)
        {
            std::fprintf(stderr, "[mods] off (WOTM_MODS=0)\n");
            return;
        }
        dir = e;
    }
    else
        dir = wotm::mods::defaultDir(fs::path(elfPath).parent_path(), std::getenv("WOTM_REPO"));
    const size_t n = Registry::get().scan(dir);
    // Hooks on whenever mods are on, even with an empty or missing folder: a skin the character creator saves in game
    // (Registry::addSkin) needs aliasOf in the search. With nothing registered both hooks are pure pass-throughs: aliasOf returns
    // the name itself, find() returns nullptr (no state, no log) and no disc LSN reaches the mod range.
    if (Registry::get().dir().empty())
        return;
    g_origSearch = runtime.lookupFunction(wotm::fn::fileCdSearchFile__FP10sceCdlFILEPc);
    g_origCdRead = runtime.lookupFunction(wotm::fn::sceCdRead);
    if (!g_origSearch || !g_origCdRead)
    {
        std::fprintf(stderr, "[mods] fileCdSearchFile/sceCdRead not found: mods off\n");
        return;
    }
    runtime.registerFunction(wotm::fn::fileCdSearchFile__FP10sceCdlFILEPc, hostLeaf<searchFile>);
    runtime.registerFunction(wotm::fn::sceCdRead, hostLeaf<cdRead>);
    std::string names;
    for (const std::string &m : Registry::get().modNames())
        names += (names.empty() ? "" : ", ") + m;
    if (n == 0)
        std::fprintf(stderr, "[mods] no mod files in %s (hooks on for skins saved in game)\n", dir.string().c_str());
    else
        std::fprintf(stderr, "[mods] %zu file(s) from %s in %s\n", n, names.c_str(), dir.string().c_str());
}
