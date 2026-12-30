// mods/ folder (MODS.md): files that override the disc's, without touching the ISO.
// Each subfolder of mods/ is a mod and mirrors the disc tree (mods/my_mod/MON/CONGAR1.TEX replaces \MON\CONGAR1.TEX). Folders
// starting with '_' or '.' are disabled. When two mods replace the same file, the last one in alphabetical order wins (like
// layers: "10_base", "20_extra"); the log says which one lost.
// The game finds files through fileCdSearchFile (sector and size) and reads by sector; each mod file gets a range of
// fake sectors beyond the end of any DVD (kFirstLsn), which the hooks (runtime/wotm_mods.inc) and the native sound reader
// serve from here. The native layer (wotm_disc.hpp: movies, icon, photos and the save list's monster) looks things up here by name.
// Host only: doesn't depend on the runtime. The scan runs once, before boot (scan); after that only addSkin (the character
// creator's save) adds a skin, under m_lock, and never changes the files or their sectors. Saved maps (stages/, the map creator)
// are listed here too; their edits are applied by the runtime (wotm_stagemap.hpp).
#pragma once
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "wotm_firecolor.hpp"   // "fireColor" and "shotColor"
#include "wotm_json.hpp"
#include "wotm_stagemap.hpp"

namespace wotm::mods {

// Playable monsters: type (MonsterNewNames, m_monsterSel >> 5), in-game name and file prefix in MON/
struct MonsterInfo { int type; const char *name; const char *prefix; };
inline constexpr MonsterInfo kMonsters[] = {
    {1, "congar", "MONKEY"}, {2, "robo-47", "ROBOT"}, {3, "togera", "LIZARD"}, {4, "ultra-v", "SHOGUN"}, {5, "preytor", "MANTIS"},
    {7, "kineticlops", "ENERGY"}, {8, "magmo", "LAVA"}, {9, "raptros", "DRAGON"}, {10, "agamo", "ROCK"}, {11, "zorgulon", "ALIEN"},
};
// By name ("togera", "Robo-47", "robo47") or by prefix ("LIZARD")
inline const MonsterInfo *monsterInfo(std::string s) {
    auto norm = [](std::string t) {
        std::string o;
        for (char c : t) if (std::isalnum(static_cast<unsigned char>(c))) o += char(std::tolower(static_cast<unsigned char>(c)));
        return o;
    };
    s = norm(s);
    for (const MonsterInfo &m : kMonsters)
        if (s == norm(m.name) || s == norm(m.prefix)) return &m;
    return nullptr;
}
inline const MonsterInfo *monsterInfo(int type) {
    for (const MonsterInfo &m : kMonsters)
        if (m.type == type) return &m;
    return nullptr;
}

// Types a custom monster can use as its base: the playable ones and the bosses the port already lets you play (runtime/wotm_custom.inc)
inline constexpr MonsterInfo kCustomBases[] = {{13, "assboss", "ASSBOSS"}, {14, "jelly", "JELLY"}, {15, "final", "FINAL"}};
inline const MonsterInfo *customBase(const std::string &s) {
    if (const MonsterInfo *m = monsterInfo(s)) return m;
    for (const MonsterInfo &m : kCustomBases)
        if (s == m.name || s == m.prefix) return &m;
    return nullptr;
}

// A name a mod gives for a file the port looks up by name (a narrator's narrator/<name>.mp3): lowercase letters, digits, _ and -, up to
// 32, so it can't climb out of the folder it is looked up in
inline bool plainName(const std::string &s) {
    return !s.empty() && s.size() <= 32 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}
// A file a mod names in its JSON ("logo", "portrait"): `rel` looked up in `folder` (the monster's), then in the mod root `mod`, and only
// inside `mod`: an absolute path, '..' climbing out or a link that leads out of the mod finds nothing. The path found (normalized), or
// empty.
// `p` is below folder `root`, by their components alone (no file system lookup: canonical and relative paths come out empty in the
// browser's OPFS folder). The components of p below root, in `below` when given.
inline bool lexicallyInside(const std::filesystem::path &root, const std::filesystem::path &p, std::vector<std::filesystem::path> *below = nullptr) {
    namespace fs = std::filesystem;
    auto parts = [](const fs::path &x) {
        std::vector<fs::path> v;
        for (const fs::path &c : x.lexically_normal())
            if (!c.empty()) v.push_back(c);
        return v;
    };
    const std::vector<fs::path> a = parts(root), b = parts(p);
    if (b.size() <= a.size() || !std::equal(a.begin(), a.end(), b.begin())) return false;
    if (std::any_of(b.begin() + std::ptrdiff_t(a.size()), b.end(), [](const fs::path &c) { return c == ".."; })) return false;
    if (below) below->assign(b.begin() + std::ptrdiff_t(a.size()), b.end());
    return true;
}
inline std::filesystem::path insideMod(const std::filesystem::path &mod, const std::filesystem::path &folder, const std::string &rel) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path r = fs::u8path(rel);
    if (rel.empty() || r.is_absolute() || r.has_root_name() || r.has_root_directory()) return {};
    for (const fs::path &base : {folder, mod}) {
        const fs::path p = (base / r).lexically_normal();
        std::vector<fs::path> below;
        if (!lexicallyInside(mod, p, &below) || !fs::is_regular_file(p, ec)) continue;
        fs::path at = mod.lexically_normal();   // no link on the way down from the mod (where the file system has links)
        bool link = false;
        for (const fs::path &c : below)
            link = link || fs::is_symlink(at /= c, ec);
        if (!link) return p;
    }
    return {};
}

// AiReset::setAi's file name ("rst/lizard1.aic", or "<stage>/lizard1.aic" in the adventure) for a custom with its own .AIC:
// "rst/<stem><difficulty>.aic" (the custom has no per-stage .AIC). Empty when the name has no difficulty digit 0..2 before ".aic".
inline std::string ownAicName(const std::string &game, const std::string &stem) {
    if (game.size() < 6) return {};
    const char d = game[game.size() - 5];
    if (d < '0' || d > '2') return {};
    return "rst/" + stem + d + ".aic";
}
// The costume in a loaded monster file's name ("LIZARD12" -> 12); -1 without trailing digits
inline int costumeOfFile(const std::string &name) {
    size_t b = name.size();
    while (b > 0 && std::isdigit(static_cast<unsigned char>(name[b - 1]))) --b;
    return b < name.size() ? std::atoi(name.c_str() + b) : -1;
}

// Another type's special ("special" in monster.json): empty = it works on any body; otherwise the model from its owner's .NGP it uses.
// The database registers those models from the monster that brings them (effect, bugs, head, disc, projectiles); on another type's
// body they don't exist and the special never starts, holds the monster in its wind-up or brings the game down.
// A custom with its own files can bring copies of those parts under ids the game ignores (tools/ngpgraft.py: weapon model 4000..4042
// -> id + 0x100, SpecFxAnim -> id + 0x80); the port registers them for that monster only (wotm_custom.inc). specialParts: the ids its own
// .NGP must have for that type's special to work; empty = that special can't use copied parts yet.
inline std::vector<uint32_t> specialParts(int type) {
    switch (type) {
    case 2: return {4005 + 0x100, 0x11FF + 0x80};   // the missile (weapon 13) and the shock dome it opens on impact
    default: return {};
    }
}
// The node ids of a monster .NGP image (uncompressed, prelinked at 0xA00000): its roots and the GROUPs down to 4 levels under them
inline std::vector<uint32_t> ngpNodeIds(const std::filesystem::path &p) {
    std::vector<uint32_t> out;
    std::ifstream in(p, std::ios::binary);
    if (!in) return out;
    const std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    constexpr uint32_t kBase = 0xA00000;
    auto u32 = [&](uint32_t a, uint32_t &v) {
        if (a < kBase || a - kBase + 4 > d.size()) return false;
        std::memcpy(&v, d.data() + (a - kBase), 4);
        return true;
    };
    // a mod's file: each node once and at most 4096 of them, whatever loops or fan-out it was made with
    std::set<uint32_t> seen;
    auto walk = [&](auto &&self, uint32_t n, int depth) -> void {
        uint32_t w = 0, cnt = 0;
        if (depth > 4 || seen.size() >= 4096 || !seen.insert(n & 0x0FFFFFFFu).second || !u32(n & 0x0FFFFFFFu, w)) return;
        out.push_back(w >> 18);
        if ((w & 63) != 1 || !u32((n & 0x0FFFFFFFu) + 8, cnt)) return;
        for (uint32_t k = 0, c = 0; k < (cnt & 0xFFFFu) && k < 512; ++k)
            if (u32((n & 0x0FFFFFFFu) + 0x20 + 4 * k, c)) self(self, c, depth + 1);
    };
    uint32_t roots = 0;
    if (d.size() < 8 || !u32(kBase, roots)) return out;
    for (uint32_t i = 0, r = 0; i < roots && i < 16; ++i)
        if (u32(kBase + 4 + 4 * i, r)) walk(walk, r, 0);
    return out;
}
// An .NGP in the own files folder has every one of `ids`
inline bool filesHaveIds(const std::filesystem::path &files, const std::vector<uint32_t> &ids) {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (auto it = fs::directory_iterator(files, ec); it != fs::directory_iterator(); it.increment(ec)) {
        if (ec) break;
        std::string ext = it->path().extension().string();
        for (char &ch : ext) ch = char(std::toupper(static_cast<unsigned char>(ch)));
        if (ext != ".NGP") continue;
        const std::vector<uint32_t> have = ngpNodeIds(it->path());
        if (std::all_of(ids.begin(), ids.end(), [&](uint32_t i) { return std::find(have.begin(), have.end(), i) != have.end(); }))
            return true;
    }
    return false;
}
inline const char *specialNeeds(int type) {
    switch (type) {
    case 2: return "the missile and the shock dome (weapon 4005 and SpecFxAnim 0x11FF, from ROBOT)";
    case 4: return "the hook's ball (OgreMace, from SHOGUN)";
    case 5: return "the bugs (HomingBug, from MANTIS)";
    case 8: return "the lava rocks (weapons, from LAVA)";
    case 10: return "the head (pickup, from ROCK)";
    case 11: return "the disc (attachment, from ALIEN)";
    case 13: return "the cannon's shells (weapons, from ASSBOSS)";
    default: return "";
    }
}

// Custom monsters' own sound banks the sound engine has room for (wotm::snd::kModBanks; wotm_snd.inc checks they match)
inline constexpr int kMaxOwnBanks = 6;
// Custom monster (mods/<mod>/monsters/<folder>/monster.json; MODS.md, "Custom monsters"): a new monster on the select screen (CUSTOM
// slot), which uses the code of one of the game's types (`base`) and that type's model and files, or its own ("files": a subfolder
// with .NGP+.PTR(+.TEX/.RTX), .CHR and .AIC, which becomes a mod costume of its own, like an implicit skin).
struct Custom {
    std::string id;             // "goliath" (WOTM_MATCH=goliath, the save)
    std::string name;           // what the select screen and the HUD show ("GOLIATH")
    int type = 0;               // game type (13 = assboss)
    std::string typeName;       // "assboss"
    std::string prefix;         // "ASSBOSS"
    int costume = 0;            // default costume: the disc one (0..3) or, with "files", the mod costume of its own files (4..99)
    int diskCostume = 0;        // disc costume of the JSON's "costume": base of its skins and whatever its own files lack
    std::filesystem::path files;   // its own files' folder ("files"); empty = the type's
    // .CHR and .AIC in "files": served as RST/<resetStem>.CHR and RST/<resetStem><difficulty>.AIC (wotm_custom.inc swaps the name
    // in charreset/AiReset); otherwise the type's
    std::string resetStem;
    bool ownChr = false;
    bool ownAic = false;
    // .BNK in "files": its own sound bank, with the type bank's sound numbers (wotm_snd.inc swaps it in around this instance's sounds);
    // empty = the type's. One named GENAM* (GENAMB_S.BNK, GENAM_LS.BNK) is its own common bank instead (BANK_AMBIENT: sprint, ram, drag...)
    std::filesystem::path bank;
    std::filesystem::path ambientBank;
    // A .BNK in "files" named after the borrowed special's owner ("special"; ROBOT_S.BNK): the sounds the special plays from that type's
    // bank come from it (wotm_snd.inc); empty = the game's bank, which is only loaded with that monster in the fight
    std::filesystem::path specialBank;
    bool specialRoar = false;   // "specialRoar": its special starts with its cry (the entry cinema's sound; wotm_custom.inc)
    int special = 0;            // the type whose special it uses ("special": "congar"; wotm_custom.inc); 0 = its own type's
    // "rootTurn": {"<animation>": [degrees...]}: how far the character turns during the animation, cumulative from its first frame, one
    // entry per frame (positive toward +x, like the game's heading); the game turns the monster by it (wotm_custommoves.hpp)
    std::map<int, std::vector<float>> rootTurn;
    // "fallBlend": frames over which the jump's rise layer (animation 33) fades after the peak, so the fall (34) shows whole (0 = cut;
    // -1 = as the game: weighted by the vertical speed until near the ground)
    int fallBlend = -1;
    bool landOnTouch = false;   // "landOnTouch": the jump's landing layer (35) only on touchdown, no landing pose in the air
    std::string cameraFrom;     // MonsterLongNames of the .CHR to take the camera from ("lizard"); empty = its own type's
    float cameraScale = 1.f;    // distances for the borrowed camera
    std::string narrator;       // narrator/<name>.mp3 (empty = the type's)
    uint32_t fireColor = 0;     // "fireColor" (0x01RRGGBB; wotm_firecolor.hpp): Togera's fire effects it makes, in that color; 0 = the game's
    uint32_t shotColor = 0;     // "shotColor": its type's standard shot (light, body, explosion) in that color; 0 = the game's
    std::string costumeName;    // its own costume's name in the select screen's costume list ("costumeName"; empty = "FROM MOD <mod>")
    std::filesystem::path logo;   // a 2:1 PNG with its name ("logo"): the select screen and the save list; empty = the name in text
    bool ai = false;            // a CPU can use it (CPU slot on the select screen)
    std::filesystem::path portrait;   // HUD portrait PNG (empty = the one from the .RTX)
    int portraitTex = -1;       // portrait texId in <PREFIX><costume>.RTX
    // "kind": the port's own rules for the monster; "mecha" = the final boss's robot (shield and laser, wotm_custom.inc and
    // wotm_mecha.hpp), on Jelly's base with tools/mechamon.py's files; empty = the type's
    std::string kind;
    std::string mod;
    std::filesystem::path dir;
};

// The custom has something of its own the fight hooks act on (wotm_custom.inc, wotm_snd.inc): without any, they skip it
inline bool usesOwnFiles(const Custom &c) {
    return c.ownChr || c.ownAic || !c.bank.empty() || !c.ambientBank.empty() || c.specialRoar || c.special || !c.rootTurn.empty() ||
           c.fallBlend >= 0 || c.landOnTouch || !c.specialBank.empty() || !c.kind.empty();
}

// A custom's own bank (Registry::ownBanks)
struct OwnBank {
    const Custom *custom;
    std::filesystem::path file;
    enum Kind { Sound, Common, Special } kind;   // its sound bank, its common bank (GENAM*), its borrowed special's bank
};

// A name cased like the game's monster names ("GODZILLA 90S" -> "Godzilla 90s")
inline std::string titleCase(std::string n) {
    for (size_t i = 0; i < n.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(n[i]);
        n[i] = char(i == 0 || n[i - 1] == ' ' ? std::toupper(ch) : std::tolower(ch));
    }
    return n;
}

// Mod costume (mods/<mod>/skins/<folder>/skin.json)
// The mods folder when WOTM_MODS is not set. mods/ next to the ELF, with that exact name: Windows paths ignore case, so a "MODS"
// or "Mods" folder would also answer to "mods" (the disc's own MOD/, the IRXs, is another name and never matches); without one,
// the repo's (WOTM_REPO, which run_live.bat and the launcher pass), so the mods shipped in the repo work without copying anything.
// In the browser the ELF is on the read-only streamed disc: mods/ in the working folder instead (/save, the browser's private
// file system, wotm_webfs.cpp), where the creators save and imports land, and which survives a reload.
inline std::filesystem::path defaultDir(const std::filesystem::path &elfDir, const char *repo) {
#ifdef __EMSCRIPTEN__
    (void)elfDir, (void)repo;
    return "mods";
#else
    namespace fs = std::filesystem;
    auto modsIn = [](const fs::path &parent) {
        std::error_code ec;
        for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().filename() == "mods" && it->is_directory(ec))
                return true;
        return false;
    };
    if (!modsIn(elfDir) && repo && *repo && modsIn(fs::path(repo)))
        return fs::path(repo) / "mods";
    return elfDir / "mods";
#endif
}

struct Skin {
    int monster = 0;            // monster type
    std::string monsterName;    // "togera" (in a custom's skin, the custom's id)
    std::string custom;         // id of the custom monster that owns the skin (empty: skin for a game monster); only shows up in its list
    std::string prefix;         // "LIZARD"
    std::string id;             // "green" (the save stores "togera/green")
    std::string name;           // what the select screen shows
    int base = 0;               // disc costume that supplies whatever is missing (and the costume's sounds)
    bool ai = false;            // randomly picked AIs can use it
    int index = 0;              // in-game costume (4..99), for this run only
    bool own = false;           // a custom's own files ("files"): its default costume, not a skin in its list
    uint32_t fireColor = 0;     // "fireColor"/"shotColor" of the skin; 0 = its custom's, or the game's
    uint32_t shotColor = 0;
    std::string narrator;       // narrator/<name>.mp3 when the skin is confirmed ("narrator"; empty = the custom's or the type's)
    std::string mod;
    std::filesystem::path dir;
};
// The narrations to try when a costume is confirmed, before the type's own: the skin's, then the custom's
inline std::vector<std::string> narratorChain(const Skin *k, const Custom *cu) {
    std::vector<std::string> v;
    if (k && !k->narrator.empty()) v.push_back(k->narrator);
    if (cu && !cu->narrator.empty()) v.push_back(cu->narrator);
    return v;
}
// Saved map (mods/<mod>/stages/<id>/stage.json; spec docs/superpowers/specs/2026-11-09-map-creator-design.md, "Saved map"):
// map.id is the folder name, map.dir the folder. The baseHash is checked against the loaded image at load, not here.
struct Stage {
    stagemap::Map map;
    std::filesystem::path photo;   // photo.png in the folder (the stage-select picture); empty if there's none
    std::string mod;
};

// A skin's PNG: only applies to its own costume's file (stem "LIZARD4"), never to the base costume
struct SkinPng { std::string stem; std::filesystem::path host; std::string mod, rel; };

// Stages that an upstream custom stage can use as base (GameLevelNames index, file name, and which PTS/ files exist on the disc;
// all have the four LVL/ files and RST/<NAME>.MRS). Excluded: the 6 scripted stages (AIRPORT, 3-MILE, SANFRAN, ISLAND, TOKYO,
// VOLCANO) and TRAINING (no .FOP/.PED).
struct StageBase { int level; const char *name; const char *pts; };
inline constexpr StageBase kStageBases[] = {
    {1, "CENTRAL", "SPT PUP FOP PED AIP"}, {2, "VEGAS", "SPT PUP FOP PED AIP"},  {3, "CANYON2", "SPT PUP FOP PED AIP"},
    {4, "METRO", "SPT PUP FOP PED"},       {10, "UFO", "SPT PUP FOP PED AIP"},   {11, "CAPITOL", "SPT PUP FOP PED AIP"},
    {13, "CANYON1", "SPT PUP AIP"},        {14, "MINISF", "SPT PUP FOP PED AIP"}, {16, "TOKYODM", "SPT PUP FOP PED AIP"},
};
inline const StageBase *stageBase(std::string s) {
    for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    for (const StageBase &b : kStageBases)
        if (s == b.name || s == std::to_string(b.level)) return &b;
    return nullptr;
}
// GameLevelNames[0..27] (file names of all stock and dev-team stages; custom stage ids may not collide with them)
inline constexpr const char *kLevelFiles[28] = {
    "NULL", "CENTRAL", "VEGAS", "CANYON2", "METRO", "AIRPORT", "3-MILE", "SANFRAN", "ISLAND", "TOKYO", "UFO", "CAPITOL", "TRAINING", "CANYON1",
    "MINISF", "VOLCANO", "TOKYODM", "DYLAN", "DAVID", "LARS", "JENN", "YEON", "JACOB", "STEVE", "PIERRE", "DBALL", "BIGSHOT", "CRUSH"};
inline constexpr int kFirstStageSlot = 18, kStageSlots = 6;   // slots 18..23 (dev-team test stages with no files)

// Upstream custom stage (MODS.md, "Custom stages"): mods/<mod>/stages/<folder>/stage.json ({"id", "name", "base", "narrator", "random"}).
// Loads its files by id (disc aliases to the base stage's files, plus any PTS/<ID>.* or RST/<ID>.MRS in the folder) and runs the base's
// per-stage code (wotm_stages::activate swaps m_levelNum to base and GameLevelNames[base] to id).
struct CustomStage {
    std::string id;         // lowercase, 1..8 letters/digits starting with a letter (fileStatus stores up to 8)
    std::string name;       // up to 17 printable ASCII chars (GameLevelLongNames, 18 bytes)
    const StageBase *base = nullptr;
    int slot = 0;           // slot 18..23
    std::string narrator;   // narrator/<name>.mp3 on confirm (empty = silent)
    bool random = true;     // included in RANDOM stage draw
    bool ownAip = false;    // folder brings its own .AIP
    std::string mod;
    std::filesystem::path dir;
    std::filesystem::path photo;   // optional photo.png for stage select preview
    std::string upperId() const {
        std::string r = id;
        for (char &c : r) c = char(std::toupper(static_cast<unsigned char>(c)));
        return r;
    }
};

// Fixed-size game file buffers: RST/* and *.AIC load into resetcom::m_data[0xC000], PTS/* into a 0x4000 buffer copied to
// PointToolKit::points[256] (8-byte header + 256 x 64 bytes). Files larger than this cap are served truncated to cap.
inline uint32_t fixedCap(const std::string &rel) {
    if (rel.rfind("PTS/", 0) == 0) return 0x4000u;
    if (rel.rfind("RST/", 0) == 0) return 0xC000u;
    if (rel.size() > 4 && rel.substr(rel.size() - 4) == ".AIC") return 0xC000u;
    return 0;
}

struct File {
    std::string rel;              // "MON/CONGAR1.TEX" (uppercase, '/')
    std::filesystem::path host;   // file on the PC
    std::string mod;              // mod folder name
    uint64_t size = 0;
    uint32_t lsn = 0, sectors = 0;   // fake range: [lsn, lsn + sectors)
    mutable bool logged = false;     // the game's first lookup has already been logged
};

// A PNG texture's name (wotm_texmods.hpp, MODS.md): "lizard0_t0004.png" -> (LIZARD0, false, 4); "shell_rtx_t0012.png" -> (SHELL, true, 12)
inline bool textureName(const std::string &file, std::string &stem, bool &rtx, uint32_t &id) {
    std::string n = file;
    for (char &c : n) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (n.size() < 7 || n.compare(n.size() - 4, 4, ".PNG") != 0) return false;
    n.resize(n.size() - 4);
    static const std::string kGray = "_SEMPALETA";   // tools/tex.py export without the palette found (comes out gray); the name works the same
    if (n.size() > kGray.size() && n.compare(n.size() - kGray.size(), kGray.size(), kGray) == 0) n.resize(n.size() - kGray.size());
    const size_t t = n.rfind("_T");
    if (t == std::string::npos || t == 0 || t + 2 >= n.size()) return false;
    uint32_t v = 0;
    for (size_t i = t + 2; i < n.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(n[i])) || v > 99999) return false;
        v = v * 10 + uint32_t(n[i] - '0');
    }
    stem = n.substr(0, t);
    rtx = stem.size() > 4 && stem.compare(stem.size() - 4, 4, "_RTX") == 0;
    if (rtx) stem.resize(stem.size() - 4);
    id = v;
    return !stem.empty();
}

// A mod file that only changes pixels: a PNG named as a texture (textureName) outside the folders the registry reads another way
// (skins/, monsters/, stages/, levels/, props/). `rel`: its path inside the mod, any case, '/'. The digest and the fake sectors leave it out.
inline bool isTextureFile(const std::string &rel) {
    std::string up = rel;
    for (char &c : up) c = char(std::toupper(static_cast<unsigned char>(c)));
    for (const char *other : {"SKINS/", "MONSTERS/", "STAGES/", "LEVELS/", "PROPS/"})
        if (up.rfind(other, 0) == 0) return false;
    std::string stem;
    bool rtx = false;
    uint32_t id = 0;
    return textureName(up.substr(up.find_last_of('/') + 1), stem, rtx, id);
}

// Digest of the enabled mods in `dir` (subfolders not starting with '_' or '.'): path and contents of every file, in name order,
// except PNG textures (isTextureFile), which never reach the simulation. Network play puts it in the config hash (every PC with
// the same mods). 0 = no mod files.
inline uint64_t digest(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(dir, ec)) return 0;
    std::vector<std::pair<std::string, fs::path>> files;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if (!e.is_directory(ec) || n.empty() || n[0] == '_' || n[0] == '.') continue;
        for (auto it = fs::recursive_directory_iterator(e.path(), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (it->is_regular_file(ec) && !isTextureFile(it->path().lexically_relative(e.path()).generic_string()))
                // lexically: fs::relative looks the paths up and gives "" in the browser's OPFS folder
                files.emplace_back(it->path().lexically_relative(dir).generic_string(), it->path());
    }
    if (files.empty()) return 0;
    std::sort(files.begin(), files.end());
    uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a
    auto mix = [&h](const char *p, size_t n) { for (size_t i = 0; i < n; ++i) h = (h ^ uint8_t(p[i])) * 0x100000001b3ull; };
    std::vector<char> buf(1 << 16);   // on the heap: the browser build's test threads have small stacks
    for (const auto &[rel, host] : files) {
        mix(rel.c_str(), rel.size() + 1);
        std::ifstream in(host, std::ios::binary);
        while (in.read(buf.data(), std::streamsize(buf.size())) || in.gcount() > 0) mix(buf.data(), size_t(in.gcount()));
        mix("\0", 1);
    }
    return h ? h : 1;
}

class Registry {
public:
    static constexpr uint32_t kFirstLsn = 0x00800000u;   // 16 GB in 2 KB sectors: beyond any DVD (~2.3 M sectors)
    static constexpr uint64_t kMaxSize = 256ull << 20;

    static Registry &get() { static Registry r; return r; }

    static std::string key(std::string rel) {
        std::replace(rel.begin(), rel.end(), '\\', '/');
        while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
        for (char &c : rel) c = char(std::toupper(static_cast<unsigned char>(c)));
        return rel;
    }
    // Name as the game builds it ("\LVL\CENTRAL.NGP;1", "cdrom0:\SND\SHELL_S.BNK;1") -> "LVL/CENTRAL.NGP"
    static std::string keyFromGame(std::string name) {
        if (const auto c = name.find(':'); c != std::string::npos) name = name.substr(c + 1);
        if (const auto sc = name.find(';'); sc != std::string::npos) name = name.substr(0, sc);
        return key(name);
    }

    // Reads the mods/ folder (once). Returns how many files were added.
    size_t scan(const std::filesystem::path &dir) {
        namespace fs = std::filesystem;
        std::error_code ec;
        m_dir = dir;
        if (dir.empty() || !fs::is_directory(dir, ec)) { m_ready = true; return 0; }
        std::vector<fs::path> mods;
        for (const auto &e : fs::directory_iterator(dir, ec)) {
            const std::string n = e.path().filename().string();
            if (e.is_directory(ec) && !n.empty() && n[0] != '_' && n[0] != '.') mods.push_back(e.path());
        }
        std::sort(mods.begin(), mods.end(), [](const fs::path &a, const fs::path &b) { return key(a.filename().string()) < key(b.filename().string()); });
        for (const fs::path &m : mods) {
            m_mods.push_back(m.filename().string());
            for (auto it = fs::recursive_directory_iterator(m, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) break;
                if (!it->is_regular_file(ec)) continue;
                // by name: fs::relative looks the paths up and gives "" in the browser's OPFS folder
                const std::string rel = key(it->path().lexically_relative(m).generic_string());
                if (it->is_symlink(ec)) {   // a mod's files are its own, as its logo and portrait paths (insideMod)
                    std::fprintf(stderr, "[mods] %s/%s ignored: a link\n", m_mods.back().c_str(), rel.c_str());
                    continue;
                }
                const uint64_t size = it->file_size(ec);
                if (rel.empty() || ec) continue;
                if (rel.rfind("SKINS/", 0) == 0) continue;   // skins/<id>/: new costumes (scanSkins), don't override the disc
                if (rel.rfind("MONSTERS/", 0) == 0) continue;   // monsters/<id>/: custom monsters (scanCustoms)
                if (rel.rfind("STAGES/", 0) == 0) continue;   // stages/<id>/: saved maps (scanStages)
                if (rel.rfind("LEVELS/", 0) == 0) continue;   // levels/<STAGE>.json: level patches, read by path (wotm_levelpatch.inc), never a disc file
                if (rel.rfind("PROPS/", 0) == 0) continue;    // props/<MODEL>/: level patch props, read by path (wotm_levelpatch.inc), never a disc file
                if (size > kMaxSize) { std::fprintf(stderr, "[mods] %s/%s ignored: larger than 256 MB\n", m_mods.back().c_str(), rel.c_str()); continue; }
                // a PNG texture is no disc file the game asks for: the texture index finds it by name, with no fake sectors
                File &f = (isTextureFile(rel) ? m_textures : m_files)[rel];
                if (!f.mod.empty()) std::fprintf(stderr, "[mods] %s: %s beats %s\n", rel.c_str(), m_mods.back().c_str(), f.mod.c_str());
                f.rel = rel;
                f.host = it->path();
                f.mod = m_mods.back();
                f.size = size;
            }
        }
        scanCustoms(mods);   // before the skins: a skin can belong to a custom
        scanSkins(mods);
        for (Custom &c : m_customs) {   // "files": the default costume becomes its own files'
            if (c.files.empty()) continue;
            const auto k = std::find_if(m_skins.begin(), m_skins.end(), [&](const Skin &s) { return s.own && s.custom == c.id; });
            if (k == m_skins.end()) {
                std::fprintf(stderr, "[mods] monster %s: \"files\" not used (see above); using disc costume %d\n", c.id.c_str(), c.diskCostume);
                c.files.clear();
                continue;
            }
            c.costume = k->index;
            scanResetFiles(c);
        }
        capOwnBanks();
        scanStages(mods);
        // Sector ranges in name order (stable across runs), with one spare sector between files
        uint32_t next = kFirstLsn;
        for (auto &[rel, f] : m_files) {
            f.sectors = uint32_t((f.size + 2047) / 2048);
            f.lsn = next;
            next += std::max(f.sectors, 1u) + 1;
            m_byLsn.push_back(&f);
        }
        m_ready = true;
        return m_files.size() + m_alias.size() + m_textures.size();
    }

    bool ready() const { return m_ready; }
    const std::filesystem::path &dir() const { return m_dir; }
    const std::vector<std::string> &modNames() const { return m_mods; }
    size_t count() const { return m_files.size(); }
    const std::map<std::string, File> &files() const { return m_files; }
    // the PNG textures (isTextureFile) found by the scan, by path inside their mod: no fake sectors (lsn 0)
    const std::map<std::string, File> &textures() const { return m_textures; }

    const File *find(const std::string &rel) const {
        if (!m_ready || m_files.empty()) return nullptr;
        const auto it = m_files.find(key(rel));
        return it == m_files.end() ? nullptr : &it->second;
    }
    // The base costume's file that a mod costume uses in place of what the skin folder didn't provide ("MON/LIZARD4.NGP" ->
    // "MON/LIZARD1.NGP"); otherwise the name itself. What gets read from disc is always aliasOf(rel).
    std::string aliasOf(const std::string &rel) const {
        std::lock_guard<std::mutex> lk(m_lock);   // addSkin (EE thread) adds aliases; the window, sound and movie threads read them
        if (!m_ready || m_alias.empty()) return key(rel);
        const auto it = m_alias.find(key(rel));
        return it == m_alias.end() ? key(rel) : it->second;
    }
    // True when `rel` is a custom stage alias that must always come from the disc (never overridden by a base-stage mod file)
    bool discAlias(const std::string &rel) const {
        std::lock_guard<std::mutex> lk(m_lock);
        return m_ready && !m_discAlias.empty() && m_discAlias.count(key(rel)) != 0;
    }
    // Mod file serving `rel`: nullptr for disc-only custom stage aliases, otherwise find(aliasOf(rel))
    const File *served(const std::string &rel) const { return discAlias(rel) ? nullptr : find(aliasOf(rel)); }
    std::string hostPath(const std::string &rel) const {
        const File *f = served(rel);
        return f ? f->host.string() : std::string{};
    }

    // ---- mod skins (costumes 4 and up) ----
    // addSkin runs on the EE thread and may grow m_skins (moving it) or rewrite one of its skins. skins() and the Skin pointers
    // below are for the EE thread (and boot), used right away; another thread only gets values (customCostumes, skinPngs, aliasOf).
    const std::vector<Skin> &skins() const { return m_skins; }
    // Skin by monster type (MonsterNewNames) and by id ("green") or "monster/id"; nullptr if there's none.
    // With "monster/id", the monster has to match (the same id can exist on Togera and on a Togera-based custom).
    const Skin *skin(int monster, std::string id) const {
        std::string owner;
        if (const auto s = id.find('/'); s != std::string::npos) owner = lower(id.substr(0, s)), id = id.substr(s + 1);
        std::lock_guard<std::mutex> lk(m_lock);
        for (const Skin &k : m_skins)
            if (k.monster == monster && k.id == lower(id) && (owner.empty() || owner == k.monsterName)) return &k;
        return nullptr;
    }
    // The mod that registered this monster's skin with this id ("" when there's none), by value
    std::string skinOwner(int monster, const std::string &id) const {
        std::lock_guard<std::mutex> lk(m_lock);
        for (const Skin &k : m_skins)
            if (k.monster == monster && k.id == lower(id)) return k.mod;
        return {};
    }
    // A custom monster's costumes: the one from monster.json and its skins, in that order
    std::vector<int> customCostumes(const Custom &c) const {
        std::vector<int> v{c.costume};
        std::lock_guard<std::mutex> lk(m_lock);   // the selection screen's custom list draws on the window thread
        for (const Skin &k : m_skins)
            if (k.custom == c.id && !k.own) v.push_back(k.index);
        return v;
    }
    const Skin *skinByIndex(int monster, int index) const {
        std::lock_guard<std::mutex> lk(m_lock);
        for (const Skin &k : m_skins)
            if (k.monster == monster && k.index == index) return &k;
        return nullptr;
    }
    // A color of a monster in a costume ("fireColor", "shotColor"): the skin's, or its custom's; 0 = the game's
    uint32_t colorOf(int monster, int costume, uint32_t Skin::*skinKey, uint32_t Custom::*customKey) const {
        const Skin *k = costume >= 4 ? skinByIndex(monster, costume) : nullptr;
        if (!k) return 0;
        if (k->*skinKey) return k->*skinKey;
        const Custom *cu = k->custom.empty() ? nullptr : custom(k->custom);
        return cu ? cu->*customKey : 0;
    }
    // The custom a costume belongs to (its own files' costume or one of its skins); nullptr for a game monster's costume
    const Custom *customOfCostume(int monster, int costume) const {
        const Skin *k = costume >= 4 ? skinByIndex(monster, costume) : nullptr;
        return k && !k->custom.empty() ? custom(k->custom) : nullptr;
    }
    // A copy: texmods::Index reads it on the window thread while addSkin may add to it
    std::vector<SkinPng> skinPngs() const {
        std::lock_guard<std::mutex> lk(m_lock);
        return m_skinPngs;
    }

    // Registers one skin folder after the scan (the character creator's save): the next free costume index of its monster, or the
    // index it already has when the same monster/id came from this folder before (overwrite, in place). Nothing already registered
    // moves: no other skin's index, no sector range (the folder's model files wait for a restart, placeSkin). Returns the skin
    // (valid until the next addSkin; EE thread), or nullptr with the reason in `why` and nothing changed. Its PNGs are the
    // skinPngs() entries with stem prefix + index (texmods::Index::add).
    const Skin *addSkin(const std::filesystem::path &folder, std::string &why) {
        namespace fs = std::filesystem;
        if (!m_ready) { why = "mods/ has not been scanned yet"; return nullptr; }
        fs::path dir = folder.lexically_normal();
        if (dir.filename().empty()) dir = dir.parent_path();   // "skins/green/"
        Skin k;
        const std::string mod = dir.parent_path().parent_path().filename().string();   // mods/<mod>/skins/<folder>
        if (!readSkin(dir, mod, k, why)) return nullptr;
        std::lock_guard<std::mutex> lk(m_lock);
        Skin *old = nullptr;
        for (Skin &s : m_skins)
            if (s.monsterName == k.monsterName && s.id == k.id) {
                if (sameDir(s.dir) != sameDir(dir)) { why = "a skin " + k.monsterName + "/" + k.id + " already comes from " + s.mod; return nullptr; }
                old = &s;
                break;
            }
        int index = 4;
        if (old) index = old->index;
        else for (const Skin &s : m_skins) if (s.monster == k.monster) index = std::max(index, s.index + 1);
        const size_t pngsBefore = m_skinPngs.size();
        if (!placeSkin(k, index, true, why)) return nullptr;
        if (!old) {
            m_skins.push_back(k);
            return &m_skins.back();
        }
        // Overwrite: the PNGs it had before go (placeSkin appended the folder's current ones after pngsBefore)
        const std::string stem = k.prefix + std::to_string(index);
        const auto end = m_skinPngs.begin() + std::ptrdiff_t(pngsBefore);
        m_skinPngs.erase(std::remove_if(m_skinPngs.begin(), end, [&](const SkinPng &p) { return p.stem == stem; }), end);
        *old = k;
        return old;
    }

    // ---- custom stages (upstream schema, slots 18..23) ----
    const std::vector<CustomStage> &customStages() const { return m_customStages; }
    const CustomStage *customStageBySlot(int slot) const {
        for (const CustomStage &s : m_customStages)
            if (s.slot == slot) return &s;
        return nullptr;
    }
    const CustomStage *customStageById(const std::string &id) const {
        const std::string lo = lower(id);
        for (const CustomStage &s : m_customStages)
            if (s.id == lo) return &s;
        return nullptr;
    }
    std::vector<SkinPng> stagePngs() const {
        std::lock_guard<std::mutex> lk(m_lock);
        return m_stagePngs;
    }

    // ---- saved maps (map creator, deprecated) ----
    // A copy, sorted by id (every PC lists them in the same order)
    std::vector<Stage> stages() const {
        std::lock_guard<std::mutex> lk(m_lock);
        return m_stages;
    }
    // The [stages] log lines of the scan (also on stderr): what was listed and what was skipped, with the reason
    std::vector<std::string> stageLog() const {
        std::lock_guard<std::mutex> lk(m_lock);
        return m_stageLog;
    }
    // Map folder name rule (the same as the map creator's ids): starts with a letter, then a-z, 0-9 and _, up to 16
    static bool validStageId(const std::string &id) {
        return !id.empty() && id.size() <= 16 && id[0] >= 'a' && id[0] <= 'z' &&
               id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
    }

    // ---- custom monsters ----
    const std::vector<Custom> &customs() const { return m_customs; }
    // The customs' own banks in the order the sound engine loads them, which gives their handles (wotm_snd.inc): by custom id, its bank,
    // its common bank, then its special's bank. The same on every PC with the same mods.
    std::vector<OwnBank> ownBanks() const {
        std::vector<OwnBank> v;
        for (const Custom &c : m_customs) {
            if (!c.bank.empty()) v.push_back({&c, c.bank, OwnBank::Sound});
            if (!c.ambientBank.empty()) v.push_back({&c, c.ambientBank, OwnBank::Common});
            if (!c.specialBank.empty()) v.push_back({&c, c.specialBank, OwnBank::Special});
        }
        return v;
    }
    const Custom *custom(const std::string &id) const {
        for (const Custom &c : m_customs)
            if (c.id == lower(id)) return &c;
        return nullptr;
    }
    // The custom that uses this type and costume (the first one), for the fight hooks
    const Custom *customByType(int type, int costume = -1) const {
        for (const Custom &c : m_customs)
            if (c.type == type && (costume < 0 || c.costume == costume)) return &c;
        return nullptr;
    }
    static bool isModLsn(uint32_t lsn) { return lsn >= kFirstLsn; }
    const File *findLsn(uint32_t lsn) const {
        if (!isModLsn(lsn)) return nullptr;
        auto it = std::upper_bound(m_byLsn.begin(), m_byLsn.end(), lsn, [](uint32_t l, const File *f) { return l < f->lsn; });
        if (it == m_byLsn.begin()) return nullptr;
        const File *f = *(it - 1);
        return lsn < f->lsn + std::max(f->sectors, 1u) ? f : nullptr;
    }

    // Reads `sectors` sectors starting at the fake LSN; anything past the end of the file comes back zeroed. false: LSN outside the mods.
    bool read(uint32_t lsn, uint32_t sectors, uint8_t *dst, size_t bytes) const {
        const File *f = findLsn(lsn);
        if (!f) return false;
        std::memset(dst, 0, bytes);
        const uint64_t off = uint64_t(lsn - f->lsn) * 2048;
        if (off >= f->size) return true;
        const size_t n = size_t(std::min<uint64_t>({uint64_t(sectors) * 2048, uint64_t(bytes), f->size - off}));
        std::ifstream in(f->host, std::ios::binary);
        if (!in || !in.seekg(static_cast<std::streamoff>(off))) return false;
        in.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(n));
        return in.gcount() == static_cast<std::streamsize>(n);
    }

private:
    std::filesystem::path m_dir;
    std::vector<std::string> m_mods;
    std::map<std::string, File> m_files;
    std::map<std::string, File> m_textures;   // PNG textures (isTextureFile): the texture index's, never the game's
    std::vector<const File *> m_byLsn;   // in LSN order (the map is already in name order, and the LSNs follow that order)
    std::map<std::string, std::string> m_alias;   // "MON/LIZARD4.NGP" -> "MON/LIZARD1.NGP", or custom stage disc aliases
    std::set<std::string> m_discAlias;            // custom stage aliases that always read from disc
    std::vector<Skin> m_skins;
    std::vector<SkinPng> m_skinPngs;
    std::vector<SkinPng> m_stagePngs;             // custom stage folder PNGs (override stage .TEX/.RTX by custom stage stem)
    std::vector<Custom> m_customs;
    std::vector<CustomStage> m_customStages;      // upstream custom stages, slots 18..23
    std::vector<Stage> m_stages;                  // legacy map-creator maps, sorted by id
    std::vector<std::string> m_stageLog;
    std::atomic<bool> m_ready{false};
    mutable std::mutex m_lock;   // m_alias, m_skins, m_skinPngs, m_stages and m_stageLog after the scan; m_files and the rest are fixed by then

    static std::string lower(std::string s) {
        for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }
    // Child of `dir` with this name, case-insensitive
    // "fireColor" or "shotColor" of a JSON (`what`: where, for the log): 0x01RRGGBB, or 0 when absent or not #RRGGBB (logged)
    static uint32_t colorKey(const json::Value &v, const char *key, const std::string &what) {
        const json::Value *c = v.get(key);
        if (!c) return 0;
        const uint32_t rgb = c->type == json::Value::Str ? firecolor::parse(c->s) : 0;
        if (!rgb)
            std::fprintf(stderr, "[mods] %s: \"%s\" %s is not #RRGGBB\n", what.c_str(), key, c->type == json::Value::Str ? c->s.c_str() : "(not a string)");
        return rgb;
    }
    static std::filesystem::path child(const std::filesystem::path &dir, const std::string &name) {
        std::error_code ec;
        for (const auto &e : std::filesystem::directory_iterator(dir, ec))
            if (key(e.path().filename().string()) == key(name)) return e.path();
        return {};
    }

    // mods/<mod>/skins/<folder>/skin.json (MODS.md, "Skins"): {"monster", "id", "name", "base", "ai"}. Each skin becomes costume
    // <PREFIX><n> (n = 4, 5, ... per monster, in mod/id order; for this run only: the save stores "monster/id"). Whatever the folder brings
    // (.NGP+.PTR, .TEX, .RTX, PNGs) is its own; whatever is missing is the base costume's file (m_alias).
    void scanSkins(const std::vector<std::filesystem::path> &mods) {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::map<std::string, Skin> byKey;   // "togera/green"
        for (const fs::path &m : mods) {
            const fs::path dir = child(m, "skins");
            if (dir.empty() || !fs::is_directory(dir, ec)) continue;
            std::vector<fs::path> subs;
            for (const auto &e : fs::directory_iterator(dir, ec))
                if (e.is_directory(ec)) subs.push_back(e.path());
            std::sort(subs.begin(), subs.end());
            for (const fs::path &s : subs) {
                Skin k;
                std::string why;
                if (!readSkin(s, m.filename().string(), k, why)) {
                    std::fprintf(stderr, "[mods] skin %s/skins/%s ignored: %s\n", m.filename().string().c_str(), s.filename().string().c_str(), why.c_str());
                    continue;
                }
                Skin &slot = byKey[k.monsterName + "/" + k.id];
                if (!slot.id.empty())
                    std::fprintf(stderr, "[mods] skin %s/%s: %s beats %s\n", k.monsterName.c_str(), k.id.c_str(), k.mod.c_str(), slot.mod.c_str());
                slot = k;
            }
        }
        for (const Custom &cu : m_customs) {   // a custom's "files": an implicit skin with its id
            if (cu.files.empty()) continue;
            Skin k;
            k.monster = cu.type;
            k.monsterName = k.custom = k.id = cu.id;
            k.prefix = cu.prefix;
            k.name = cu.name;
            k.base = cu.diskCostume;
            k.ai = cu.ai;
            k.own = true;
            k.mod = cu.mod;
            k.dir = cu.files;
            Skin &slot = byKey[k.monsterName + "/" + k.id];
            if (!slot.id.empty())
                std::fprintf(stderr, "[mods] monster %s: the \"files\" folder beats skin %s/%s from %s\n", cu.id.c_str(), k.monsterName.c_str(), k.id.c_str(), slot.mod.c_str());
            slot = k;
        }
        for (auto &[name, k] : byKey) m_skins.push_back(k);
        std::stable_sort(m_skins.begin(), m_skins.end(), [](const Skin &a, const Skin &b) {
            return a.monster != b.monster ? a.monster < b.monster : key(a.mod) != key(b.mod) ? key(a.mod) < key(b.mod) : a.id < b.id;
        });
        std::map<int, int> next;
        std::vector<Skin> kept;
        for (Skin &k : m_skins) {
            int &n = next.emplace(k.monster, 4).first->second;
            std::string why;
            if (!placeSkin(k, n, false, why)) {
                std::fprintf(stderr, "[mods] skin %s/%s ignored: %s\n", k.monsterName.c_str(), k.id.c_str(), why.c_str());
                continue;
            }
            ++n;
            kept.push_back(k);
        }
        m_skins = std::move(kept);
    }

    // One skin folder's skin.json -> k (everything but the index). false: the folder is not a skin, with the reason in `why`.
    // Only reads the customs (fixed after scan), so addSkin calls it without m_lock.
    bool readSkin(const std::filesystem::path &folder, const std::string &mod, Skin &k, std::string &why) const {
        const std::string where = mod + "/skins/" + folder.filename().string();
        const std::filesystem::path js = child(folder, "skin.json");
        std::string text;
        if (!js.empty()) {
            std::ifstream in(js, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        json::Value v;
        std::string err;
        if (js.empty() || !json::parse(text, v, &err) || v.type != json::Value::Obj) {
            why = js.empty() ? "no skin.json" : "invalid skin.json: " + err;
            return false;
        }
        k = Skin{};
        const json::Value *mon = v.get("monster");
        const MonsterInfo *mi = mon && mon->type == json::Value::Str ? monsterInfo(mon->s) : nullptr;
        const Custom *cu = !mi && mon && mon->type == json::Value::Str ? custom(mon->s) : nullptr;
        if (!mi && !cu) {
            why = "\"monster\" is neither a playable monster (togera, congar, ...) nor a custom monster's id";
            return false;
        }
        if (cu) {   // custom's skin: a costume of the base type, offered only in the custom's list
            k.monster = cu->type;
            k.monsterName = cu->id;
            k.custom = cu->id;
            k.prefix = cu->prefix;
        } else {
            k.monster = mi->type;
            k.monsterName = mi->name;
            k.prefix = mi->prefix;
        }
        const json::Value *id = v.get("id");
        k.id = lower(id && id->type == json::Value::Str ? id->s : folder.filename().string());
        if (k.id.empty() || k.id.size() > 32 || k.id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) {
            why = "\"id\" must be only letters, digits and _ (up to 32)";
            return false;
        }
        const json::Value *nm = v.get("name");
        k.name = nm && nm->type == json::Value::Str && !nm->s.empty() ? nm->s : k.id;
        const json::Value *base = v.get("base");
        k.base = base ? int(base->asInt(0)) : cu ? cu->diskCostume : 0;
        if (k.base < 0 || k.base > 3) {
            std::fprintf(stderr, "[mods] skin %s: \"base\" %d outside 0..3, using 0\n", where.c_str(), k.base);
            k.base = 0;
        }
        const json::Value *ai = v.get("ai");
        k.ai = ai && ai->asBool(false);
        k.fireColor = colorKey(v, "fireColor", "skin " + where);
        k.shotColor = colorKey(v, "shotColor", "skin " + where);
        if (const json::Value *na = v.get("narrator"); na && na->type == json::Value::Str && !na->s.empty()) {
            if (plainName(lower(na->s)))
                k.narrator = lower(na->s);
            else
                std::fprintf(stderr, "[mods] skin %s: \"narrator\" %s may only use letters, digits, _ and -\n", where.c_str(), na->s.c_str());
        }
        k.mod = mod;
        k.dir = folder;
        return true;
    }

    // Makes k costume `index` (<PREFIX><index>): its own model files (m_files), the base's for the rest (m_alias), its PNGs (m_skinPngs).
    // false (with the reason in `why`) changes nothing. afterBoot (addSkin): the sector table is fixed after scan, so the folder's
    // .NGP/.PTR/.TEX/.RTX are left out (the base's are used) and a file that costume already had from the scan stays.
    bool placeSkin(Skin &k, int index, bool afterBoot, std::string &why) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const std::string stem = k.prefix + std::to_string(index);
        if (index > 99 || stem.size() > 8) {   // fileStatus stores names of up to 8 letters
            why = "too many costumes for " + k.monsterName;
            return false;
        }
        std::map<std::string, fs::path> own;   // extension -> file in the folder
        std::vector<fs::path> pngs;
        for (auto it = fs::recursive_directory_iterator(k.dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            const std::string ext = key(it->path().extension().string());
            if (ext == ".PNG") pngs.push_back(it->path());
            else if (ext == ".NGP" || ext == ".PTR" || ext == ".TEX" || ext == ".RTX") {
                auto &o = own[ext.substr(1)];
                if (!o.empty()) std::fprintf(stderr, "[mods] skin %s/%s: two .%s, using %s\n", k.monsterName.c_str(), k.id.c_str(), ext.c_str() + 1, o.filename().string().c_str());
                else o = it->path();
            }
        }
        if (afterBoot && !own.empty()) {
            std::fprintf(stderr, "[mods] skin %s/%s: model files in a skin added after boot are ignored until restart\n", k.monsterName.c_str(), k.id.c_str());
            own.clear();
        }
        if (own.count("NGP") != own.count("PTR")) {
            why = ".NGP and .PTR go together (the .PTR relocates the .NGP)";
            return false;
        }
        k.index = index;
        std::string brought;
        for (const char *ext : {"NGP", "PTR", "TEX", "RTX"}) {
            const std::string rel = "MON/" + stem + "." + ext;
            if (const auto o = own.find(ext); o != own.end()) {
                File &f = m_files[rel];
                f.rel = rel;
                f.host = o->second;
                f.mod = k.mod;
                f.size = fs::file_size(o->second, ec);
                brought += std::string(brought.empty() ? "" : " ") + ext;
            } else if (!afterBoot || !m_files.count(rel))
                m_alias[rel] = "MON/" + k.prefix + std::to_string(k.base) + "." + ext;
        }
        for (const fs::path &p : pngs) m_skinPngs.push_back(SkinPng{stem, p, k.mod, k.monsterName + "/" + k.id + "/" + p.filename().string()});
        std::fprintf(stderr, "[mods] skin %s/%s (\"%s\", %s) = costume %d (%s); base %d%s%s, %zu png\n", k.monsterName.c_str(), k.id.c_str(),
                     k.name.c_str(), k.mod.c_str(), k.index, stem.c_str(), k.base, brought.empty() ? "" : "; from the folder: ", brought.c_str(), pngs.size());
        return true;
    }
    // Same folder however it was written (case, "..", separators)
    static std::filesystem::path sameDir(const std::filesystem::path &p) {
        std::error_code ec;
        std::filesystem::path c = std::filesystem::weakly_canonical(p, ec);
        return ec ? p.lexically_normal() : c;
    }

    // A custom's .CHR and .AIC in "files" (its own fight numbers and AI): served as RST/C_<ID>.CHR and RST/C_<ID><d>.AIC (d = difficulty
    // 0..2). An .AIC whose name ends in 0, 1 or 2 is that difficulty's; one without a digit serves the difficulties without their own;
    // a difficulty with neither takes another's.
    // At most kMaxOwnBanks own banks in all (the sound engine's room for them): the ones past it, in ownBanks() order, are refused
    void capOwnBanks() {
        int n = 0;
        std::string last;
        for (Custom &c : m_customs)
            for (std::filesystem::path *p : {&c.bank, &c.ambientBank, &c.specialBank}) {
                if (p->empty()) continue;
                if (n < kMaxOwnBanks) {
                    ++n;
                    last = c.id;
                    continue;
                }
                std::fprintf(stderr, "[mods] monster %s: %s %s refused: room for %d custom sound banks (%s took the last)\n", c.id.c_str(),
                             p == &c.bank ? "sound bank" : p == &c.ambientBank ? "common bank" : "special's bank",
                             p->filename().string().c_str(), kMaxOwnBanks, last.c_str());
                p->clear();
            }
    }
    void scanResetFiles(Custom &c) {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path chr, aicAny, aic[3];
        c.bank.clear();
        c.ambientBank.clear();
        c.specialBank.clear();
        const MonsterInfo *sp = c.special ? monsterInfo(c.special) : nullptr;
        for (auto it = fs::recursive_directory_iterator(c.files, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            const std::string ext = key(it->path().extension().string()), stem = key(it->path().stem().string());
            fs::path *slot = nullptr;
            if (ext == ".CHR") slot = &chr;
            else if (ext == ".BNK")
                slot = stem.rfind("GENAM", 0) == 0 ? &c.ambientBank : sp && stem.rfind(sp->prefix, 0) == 0 ? &c.specialBank : &c.bank;
            else if (ext == ".AIC") slot = !stem.empty() && stem.back() >= '0' && stem.back() <= '2' ? &aic[stem.back() - '0'] : &aicAny;
            if (!slot) continue;
            if (!slot->empty())
                std::fprintf(stderr, "[mods] monster %s: two %s, using %s\n", c.id.c_str(), ext.c_str(), slot->filename().string().c_str());
            else
                *slot = it->path();
        }
        c.resetStem = "C_" + key(c.id);
        const auto add = [&](const std::string &rel, const fs::path &host) {
            File &f = m_files[rel];
            f.rel = rel;
            f.host = host;
            f.mod = c.mod;
            f.size = fs::file_size(host, ec);
        };
        std::string what;
        if (!chr.empty()) {
            add("RST/" + c.resetStem + ".CHR", chr);
            c.ownChr = true;
            what = ".CHR " + chr.filename().string();
        }
        for (int d = 0; d < 3; ++d) {
            const fs::path &p = !aic[d].empty() ? aic[d] : !aicAny.empty() ? aicAny : !aic[1].empty() ? aic[1] : !aic[0].empty() ? aic[0] : aic[2];
            if (p.empty()) continue;
            add("RST/" + c.resetStem + std::to_string(d) + ".AIC", p);
            c.ownAic = true;
            what += std::string(what.empty() ? "" : ", ") + ".AIC " + std::to_string(d) + " " + p.filename().string();
        }
        if (!c.bank.empty())
            what += std::string(what.empty() ? "" : ", ") + "sound bank " + c.bank.filename().string();
        if (!c.ambientBank.empty())
            what += std::string(what.empty() ? "" : ", ") + "common bank " + c.ambientBank.filename().string();
        if (!c.specialBank.empty())
            what += std::string(what.empty() ? "" : ", ") + "special's bank " + c.specialBank.filename().string();
        if (!what.empty())
            std::fprintf(stderr, "[mods] monster %s: %s (RST/%s)\n", c.id.c_str(), what.c_str(), c.resetStem.c_str());
    }

    // mods/<mod>/monsters/<folder>/monster.json: {"id", "name", "base", "costume", "camera": {"from", "scale" (%)}, "narrator", "ai"}.
    // Same id in two mods: the last one in alphabetical order wins, like the files.
    void scanCustoms(const std::vector<std::filesystem::path> &mods) {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::map<std::string, Custom> byId;
        for (const fs::path &m : mods) {
            const fs::path dir = child(m, "monsters");
            if (dir.empty() || !fs::is_directory(dir, ec)) continue;
            std::vector<fs::path> subs;
            for (const auto &e : fs::directory_iterator(dir, ec))
                if (e.is_directory(ec)) subs.push_back(e.path());
            std::sort(subs.begin(), subs.end());
            for (const fs::path &s : subs) {
                const std::string where = m.filename().string() + "/monsters/" + s.filename().string();
                const fs::path js = child(s, "monster.json");
                std::string text;
                if (!js.empty()) {
                    std::ifstream in(js, std::ios::binary);
                    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                json::Value v;
                std::string err;
                if (js.empty() || !json::parse(text, v, &err) || v.type != json::Value::Obj) {
                    std::fprintf(stderr, "[mods] monster %s ignored: %s\n", where.c_str(), js.empty() ? "no monster.json" : ("invalid monster.json: " + err).c_str());
                    continue;
                }
                Custom c;
                const json::Value *base = v.get("base");
                const MonsterInfo *mi = base && base->type == json::Value::Str ? customBase(lower(base->s)) : nullptr;
                if (!mi) {
                    std::fprintf(stderr, "[mods] monster %s ignored: \"base\" is not an accepted type (togera, congar, ..., assboss, jelly, final)\n", where.c_str());
                    continue;
                }
                c.type = mi->type;
                c.typeName = mi->name;
                c.prefix = mi->prefix;
                const json::Value *id = v.get("id");
                c.id = lower(id && id->type == json::Value::Str ? id->s : s.filename().string());
                if (c.id.empty() || c.id.size() > 32 || c.id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos ||
                    std::isdigit(static_cast<unsigned char>(c.id[0]))) {
                    std::fprintf(stderr, "[mods] monster %s ignored: \"id\" must be only letters, digits and _ (up to 32, starting with a letter)\n", where.c_str());
                    continue;
                }
                const json::Value *nm = v.get("name");
                c.name = nm && nm->type == json::Value::Str && !nm->s.empty() ? nm->s : c.id;
                const json::Value *co = v.get("costume");
                c.costume = co ? int(co->asInt(0)) : 0;
                if (c.costume < 0 || c.costume > 3) c.costume = 0;
                c.diskCostume = c.costume;
                // "files": a subfolder with its own .NGP+.PTR(+.TEX/.RTX), .CHR and .AIC (true = "files"); scanSkins registers it as a
                // mod costume
                if (const json::Value *fi = v.get("files"); fi && (fi->type == json::Value::Str ? !fi->s.empty() : fi->asBool(false))) {
                    const fs::path p = child(s, fi->type == json::Value::Str ? fi->s : std::string("files"));
                    if (p.empty() || !fs::is_directory(p, ec))
                        std::fprintf(stderr, "[mods] monster %s: \"files\" folder not found; using disc costume %d\n", where.c_str(), c.costume);
                    else
                        c.files = p;
                }
                if (const json::Value *cam = v.get("camera"); cam && cam->type == json::Value::Obj) {
                    if (const json::Value *f = cam->get("from"); f && f->type == json::Value::Str)
                        if (const MonsterInfo *b = customBase(lower(f->s))) c.cameraFrom = kLongNames[b->type];
                    if (const json::Value *sc = cam->get("scale"); sc && sc->type == json::Value::Int && sc->i >= 10 && sc->i <= 1000)   // in %
                        c.cameraScale = float(sc->i) / 100.f;
                }
                if (const json::Value *na = v.get("narrator"); na && na->type == json::Value::Str && !na->s.empty()) {
                    if (plainName(lower(na->s)))
                        c.narrator = lower(na->s);
                    else
                        std::fprintf(stderr, "[mods] monster %s: \"narrator\" %s may only use letters, digits, _ and -\n", where.c_str(), na->s.c_str());
                }
                if (const json::Value *cn = v.get("costumeName"); cn && cn->type == json::Value::Str) c.costumeName = cn->s;
                c.fireColor = colorKey(v, "fireColor", "monster " + where);
                c.shotColor = colorKey(v, "shotColor", "monster " + where);
                // "logo": a 2:1 PNG with the name drawn in (like SHELL.TEX's 256x128 logos), in the monster's folder or the mod root
                if (const json::Value *lo = v.get("logo"); lo && lo->type == json::Value::Str && !lo->s.empty()) {
                    if (const fs::path p = insideMod(m, s, lo->s); !p.empty())
                        c.logo = p;
                    else
                        std::fprintf(stderr, "[mods] monster %s: \"logo\" %s not found in the mod\n", where.c_str(), lo->s.c_str());
                }
                if (const json::Value *sr = v.get("specialRoar")) c.specialRoar = sr->asBool(false);
                if (const json::Value *sp = v.get("special"); sp && sp->type == json::Value::Str) {
                    const MonsterInfo *b = customBase(lower(sp->s));
                    if (!b)
                        std::fprintf(stderr, "[mods] monster %s: \"special\" %s is not a monster (togera, congar, ..., assboss, jelly, final); the type's stays\n",
                                     where.c_str(), sp->s.c_str());
                    else if (const std::vector<uint32_t> parts = specialParts(b->type);
                             b->type != c.type && *specialNeeds(b->type) && !parts.empty() && !c.files.empty() && filesHaveIds(c.files, parts)) {
                        c.special = b->type;
                        std::fprintf(stderr, "[mods] monster %s: %s's special with the parts in its own files\n", where.c_str(), b->name);
                    } else if (b->type != c.type && *specialNeeds(b->type))
                        std::fprintf(stderr, "[mods] monster %s: %s's special uses %s, which only its own model has%s; the type's stays\n",
                                     where.c_str(), b->name, specialNeeds(b->type),
                                     parts.empty() ? "" : " (copy them into its own files: tools/ngpgraft.py)");
                    else if (b->type != c.type)
                        c.special = b->type;
                }
                if (const json::Value *fb = v.get("fallBlend"); fb && fb->type == json::Value::Int && fb->i >= 0 && fb->i <= 120)
                    c.fallBlend = int(fb->i);
                if (const json::Value *lt = v.get("landOnTouch")) c.landOnTouch = lt->asBool(false);
                if (const json::Value *ki = v.get("kind"); ki && ki->type == json::Value::Str && !ki->s.empty()) {
                    if (lower(ki->s) != "mecha")
                        std::fprintf(stderr, "[mods] monster %s: \"kind\" %s is not a kind (only \"mecha\")\n", where.c_str(), ki->s.c_str());
                    else if (c.type != 14 || c.files.empty())
                        std::fprintf(stderr, "[mods] monster %s: \"kind\" mecha needs \"base\": \"jelly\" and its own files (tools/mechamon.py)\n",
                                     where.c_str());
                    else
                        c.kind = "mecha";
                }
                if (const json::Value *rt = v.get("rootTurn"); rt && rt->type == json::Value::Obj)
                    for (const auto &[k, curve] : rt->obj) {
                        const int id = std::atoi(k.c_str());
                        if (id <= 0 || id >= 300 || curve.type != json::Value::Arr || curve.arr.size() < 2) {
                            std::fprintf(stderr, "[mods] monster %s: \"rootTurn\" %s ignored (an animation 1..299 with at least 2 frames)\n",
                                         where.c_str(), k.c_str());
                            continue;
                        }
                        std::vector<float> &t = c.rootTurn[id];
                        for (const json::Value &x : curve.arr) t.push_back(float(x.asNum(0.0)));
                    }
                // "portrait": HUD portrait PNG (in the monster's folder or the mod root), replacing the <PREFIX><costume>.RTX image
                // with texId "portraitTex" (default: ASSBOSS1's, 6; the last entry in the .RTX, 128x64)
                if (const json::Value *po = v.get("portrait"); po && po->type == json::Value::Str && !po->s.empty()) {
                    const fs::path p = insideMod(m, s, po->s);
                    const json::Value *pt = v.get("portraitTex");
                    c.portraitTex = pt && pt->type == json::Value::Int ? int(pt->i) : (c.type == 13 && c.costume == 1 ? 6 : -1);
                    if (p.empty())
                        std::fprintf(stderr, "[mods] monster %s: \"portrait\" %s not found in the mod\n", where.c_str(), po->s.c_str());
                    else if (c.portraitTex < 0)
                        std::fprintf(stderr, "[mods] monster %s: \"portrait\" without \"portraitTex\" (portrait texId in the .RTX)\n", where.c_str());
                    else
                        c.portrait = p;
                }
                const json::Value *ai = v.get("ai");
                c.ai = ai && ai->asBool(false);
                c.mod = m.filename().string();
                c.dir = s;
                Custom &slot = byId[c.id];
                if (!slot.id.empty())
                    std::fprintf(stderr, "[mods] monster %s: %s beats %s\n", c.id.c_str(), c.mod.c_str(), slot.mod.c_str());
                slot = c;
            }
        }
        for (auto &[id, c] : byId) {
            std::fprintf(stderr, "[mods] custom monster %s (\"%s\", %s): base %s costume %d%s%s\n", c.id.c_str(), c.name.c_str(), c.mod.c_str(),
                         c.typeName.c_str(), c.costume, c.cameraFrom.empty() ? "" : ", camera from ", c.cameraFrom.c_str());
            m_customs.push_back(c);
        }
    }
    void stageNote(const std::string &line) {
        std::fprintf(stderr, "%s\n", line.c_str());
        m_stageLog.push_back(line);
    }
    // mods/<mod>/stages/<id>/stage.json: dispatches strictly by schema between legacy map-creator maps (baseHash/edits, deprecated)
    // and upstream custom stages (id/name/base/narrator/random, slots 18..23, PTS/<ID>.*, RST/<ID>.MRS). Mixed or unknown schemas are
    // refused with a log line naming the folder and why.
    void scanStages(const std::vector<std::filesystem::path> &mods) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto reservedCustomId = [&](const std::string &up) -> const char * {
            for (const char *n : kLevelFiles)
                if (up == n) return "a stock stage file name";
            for (const char *n : {"MONSTER", "SHELL", "SHELL2", "PRESHELL", "LOAD", "UI", "ARMY", "CRATER", "QUAKE", "MONSTERS", "OGRE", "SPIDER"})
                if (up == n) return "a reserved game file name";
            const auto prefixed = [&](const char *p) {
                const size_t n = std::strlen(p);
                return up.compare(0, n, p) == 0 && up.find_first_not_of("0123456789", n) == std::string::npos;
            };
            for (const MonsterInfo &m : kMonsters)
                if (prefixed(m.prefix)) return "a monster file name";
            for (const MonsterInfo &m : kCustomBases)
                if (prefixed(m.prefix)) return "a monster file name";
            for (const Custom &c : m_customs)
                if (key(c.id) == up) return "a custom monster id";
            return nullptr;
        };
        std::map<std::string, Stage> byId;
        std::vector<CustomStage> customFound;
        std::lock_guard<std::mutex> lk(m_lock);
        for (const fs::path &m : mods) {
            const fs::path dir = child(m, "stages");
            if (dir.empty() || !fs::is_directory(dir, ec)) continue;
            std::vector<fs::path> subs;
            for (const auto &e : fs::directory_iterator(dir, ec))
                if (e.is_directory(ec)) subs.push_back(e.path());
            // by lowercase folder name (the id), then by the name as written: the same order on every file system
            std::sort(subs.begin(), subs.end(), [](const fs::path &a, const fs::path &b) {
                const std::string na = a.filename().string(), nb = b.filename().string(), la = lower(na), lb = lower(nb);
                return la != lb ? la < lb : na < nb;
            });
            const std::string mod = m.filename().string();
            for (const fs::path &s : subs) {
                const std::string where = mod + "/stages/" + s.filename().string();
                const fs::path js = child(s, "stage.json");
                if (js.empty()) {
                    stageNote("[stages] " + where + " ignored: no stage.json");
                    continue;
                }
                std::string text;
                {
                    std::ifstream in(js, std::ios::binary);
                    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                json::Value v;
                std::string jerr;
                if (!json::parse(text, v, &jerr) || v.type != json::Value::Obj) {
                    stageNote("[stages] " + where + " ignored: stage.json: " + (jerr.empty() ? std::string("not an object") : jerr));
                    continue;
                }
                bool hasLegacy = false, hasUpstreamOnly = false;
                std::string unknownKey;
                for (const auto &[k, val] : v.obj) {
                    (void)val;
                    if (k == "baseHash" || k == "edits" || k == "copies" || k == "powerups" || k == "addPowerUps")
                        hasLegacy = true;
                    else if (k == "id" || k == "narrator" || k == "random")
                        hasUpstreamOnly = true;
                    else if (k != "name" && k != "base" && unknownKey.empty())
                        unknownKey = k;
                }
                if (hasLegacy && hasUpstreamOnly) {
                    stageNote("[stages] " + where + " ignored: stage.json mixes legacy map keys (baseHash/edits) and custom stage keys (id/narrator/random)");
                    continue;
                }
                if (hasLegacy) {
                    const std::string id = lower(s.filename().string());
                    if (!validStageId(id)) {
                        stageNote("[stages] " + where + " ignored: the folder name must start with a letter, then a-z, 0-9 and _ (up to 16)");
                        continue;
                    }
                    Stage st;
                    std::string why;
                    if (!stagemap::parse(text, st.map, why)) {
                        stageNote("[stages] " + where + " ignored: stage.json: " + why);
                        continue;
                    }
                    st.map.id = id;
                    st.map.dir = s.string();
                    st.mod = mod;
                    if (const fs::path ph = child(s, "photo.png"); !ph.empty() && fs::is_regular_file(ph, ec)) st.photo = ph;
                    if (const auto [it, added] = byId.emplace(id, st); !added)
                        stageNote("[stages] map " + id + ": " + it->second.mod + " beats " + mod);
                    continue;
                }
                if (!unknownKey.empty()) {
                    stageNote("[stages] " + where + " ignored: stage.json has unknown key \"" + unknownKey +
                              "\" (expected legacy baseHash/edits or custom stage id/name/base/narrator/random)");
                    continue;
                }
                if (!v.get("base")) {
                    stageNote("[stages] " + where + " ignored: stage.json has neither legacy map keys (baseHash/edits) nor custom stage \"base\"");
                    continue;
                }
                CustomStage cs;
                const json::Value *idv = v.get("id");
                if (idv && idv->type != json::Value::Str) {
                    stageNote("[stages] " + where + " ignored: \"id\" must be a string");
                    continue;
                }
                cs.id = lower(idv ? idv->s : s.filename().string());
                if (cs.id.empty() || cs.id.size() > 8 || !std::isalpha(static_cast<unsigned char>(cs.id[0])) ||
                    cs.id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos) {
                    stageNote("[stages] " + where + " ignored: \"id\" \"" + cs.id + "\" must be 1 to 8 letters and digits, starting with a letter");
                    continue;
                }
                if (const char *why = reservedCustomId(cs.upperId())) {
                    stageNote("[stages] " + where + " ignored: id \"" + cs.id + "\" is " + why);
                    continue;
                }
                const json::Value *basev = v.get("base");
                cs.base = basev ? stageBase(basev->type == json::Value::Str ? basev->s : basev->isNum() ? std::to_string(basev->asInt(0)) : std::string{}) : nullptr;
                if (!cs.base) {
                    stageNote("[stages] " + where + " ignored: \"base\" must be CENTRAL, VEGAS, CANYON2, METRO, UFO, CAPITOL, CANYON1, MINISF or TOKYODM");
                    continue;
                }
                const json::Value *nm = v.get("name");
                const std::string raw = nm && nm->type == json::Value::Str && !nm->s.empty() ? nm->s : cs.upperId();
                for (unsigned char c : raw)
                    if (c >= 0x20 && c < 0x7F && cs.name.size() < 17) cs.name += char(c);
                if (cs.name != raw)
                    stageNote("[stages] " + where + ": \"name\" truncated to \"" + cs.name + "\" (up to 17 ASCII chars)");
                if (const json::Value *na = v.get("narrator")) {
                    if (na->type != json::Value::Str) {
                        stageNote("[stages] " + where + " ignored: \"narrator\" must be a string");
                        continue;
                    }
                    const std::string nl = lower(na->s);
                    if (!nl.empty() && !plainName(nl)) {
                        stageNote("[stages] " + where + " ignored: \"narrator\" \"" + na->s + "\" may only use letters, digits, _ and -");
                        continue;
                    }
                    cs.narrator = nl;
                }
                if (const json::Value *rv = v.get("random")) cs.random = rv->asBool(true);
                cs.mod = mod;
                cs.dir = s;
                const auto dup = std::find_if(customFound.begin(), customFound.end(), [&](const CustomStage &o) { return o.id == cs.id; });
                if (dup != customFound.end()) {
                    stageNote("[stages] custom stage " + cs.id + ": " + cs.mod + " beats " + dup->mod);
                    *dup = cs;
                } else
                    customFound.push_back(cs);
            }
        }
        std::stable_sort(customFound.begin(), customFound.end(), [](const CustomStage &a, const CustomStage &b) {
            return key(a.mod) != key(b.mod) ? key(a.mod) < key(b.mod) : a.id < b.id;
        });
        int slot = kFirstStageSlot;
        for (CustomStage &cs : customFound) {
            if (slot >= kFirstStageSlot + kStageSlots) {
                stageNote("[stages] custom stage " + cs.id + " (" + cs.mod + ") ignored: room for " + std::to_string(kStageSlots) + " custom stages at most");
                continue;
            }
            const std::string up = cs.upperId(), bn = cs.base->name;
            std::vector<std::pair<std::string, fs::path>> entries;
            for (auto it = fs::recursive_directory_iterator(cs.dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) break;
                if (!it->is_regular_file(ec)) continue;
                std::string relPath = it->path().lexically_relative(cs.dir).generic_string();   // by name, as the mod scan (OPFS)
                if (relPath.empty()) relPath = it->path().filename().string();
                if (it->is_symlink(ec)) {
                    stageNote("[stages] custom stage " + cs.id + " (" + cs.mod + "): " + relPath + " ignored: a link");
                    continue;
                }
                entries.emplace_back(std::move(relPath), it->path());
            }
            std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
                const std::string ka = lower(a.first), kb = lower(b.first);
                return ka != kb ? ka < kb : a.first < b.first;
            });
            std::map<std::string, std::vector<std::pair<std::string, fs::path>>> ownCands;
            std::vector<std::pair<std::string, fs::path>> photoCands, pngs;
            std::string refused;
            for (const auto &[relPath, p] : entries) {
                const std::string ext = key(p.extension().string());
                const std::string fname = key(p.filename().string());
                if (ext == ".SPT" || ext == ".PUP" || ext == ".FOP" || ext == ".PED" || ext == ".AIP")
                    ownCands["PTS/" + up + ext].emplace_back(relPath, p);
                else if (ext == ".MRS")
                    ownCands["RST/" + up + ext].emplace_back(relPath, p);
                else if (ext == ".PNG") {
                    if (fname == "PHOTO.PNG") photoCands.emplace_back(relPath, p);
                    else pngs.emplace_back(relPath, p);
                } else if (ext == ".NGP" || ext == ".PTR" || ext == ".TEX" || ext == ".RTX")
                    refused += (refused.empty() ? "" : " ") + ext.substr(1);
            }
            bool duplicate = false;
            for (const auto &[rel, cands] : ownCands) {
                if (cands.size() > 1) {
                    const std::string ext = rel.substr(rel.rfind('.'));
                    stageNote("[stages] custom stage " + cs.id + " (" + cs.mod + ") ignored: multiple " + ext + " files (" +
                              cands[0].first + ", " + cands[1].first + "); keep only one");
                    duplicate = true;
                }
            }
            if (photoCands.size() > 1) {
                stageNote("[stages] custom stage " + cs.id + " (" + cs.mod + ") ignored: multiple photo.png files (" +
                          photoCands[0].first + ", " + photoCands[1].first + "); keep only one");
                duplicate = true;
            }
            if (duplicate) continue;
            if (!photoCands.empty()) cs.photo = photoCands[0].second;
            if (!refused.empty())
                stageNote("[stages] custom stage " + cs.id + ": own " + refused + " ignored (geometry and textures come from base " + bn + "; PNGs work)");
            cs.slot = slot++;
            std::string brought, disc, none;
            const auto alias = [&](const std::string &rel, const std::string &target) {
                m_alias[rel] = target;
                m_discAlias.insert(rel);
                disc += (disc.empty() ? "" : " ") + rel.substr(rel.size() - 3);
            };
            for (const char *ext : {"NGP", "PTR", "TEX", "RTX"}) alias("LVL/" + up + "." + ext, "LVL/" + bn + "." + ext);
            for (const char *ext : {"SPT", "PUP", "FOP", "PED", "AIP", "MRS"}) {
                const std::string rel = (std::strcmp(ext, "MRS") == 0 ? "RST/" : "PTS/") + up + "." + ext;
                if (const auto o = ownCands.find(rel); o != ownCands.end()) {
                    if (const auto prev = m_files.find(rel); prev != m_files.end())
                        stageNote("[stages] custom stage " + cs.id + ": " + rel + " from stage folder replaces " + prev->second.mod + "/" + rel);
                    File &f = m_files[rel];
                    f.rel = rel;
                    f.host = o->second[0].second;
                    f.mod = cs.mod;
                    f.size = fs::file_size(o->second[0].second, ec);
                    brought += (brought.empty() ? "" : " ") + std::string(ext);
                    if (std::strcmp(ext, "AIP") == 0) cs.ownAip = true;
                } else if (std::strcmp(ext, "MRS") == 0 || std::strstr(cs.base->pts, ext))
                    alias(rel, (std::strcmp(ext, "MRS") == 0 ? "RST/" : "PTS/") + bn + "." + ext);
                else
                    none += (none.empty() ? "" : " ") + std::string(ext);
            }
            for (const auto &[relPath, p] : pngs)
                m_stagePngs.push_back(SkinPng{up, p, cs.mod, "stages/" + cs.dir.filename().string() + "/" + relPath});
            stageNote("[stages] custom stage " + cs.id + " (\"" + cs.name + "\", " + cs.mod + ") = slot " + std::to_string(cs.slot) +
                      ", base " + bn + " (" + std::to_string(cs.base->level) + "); own: " + (brought.empty() ? std::string("none") : brought) +
                      "; disc: " + disc + (none.empty() ? std::string() : "; base lacks: " + none) + "; " + std::to_string(pngs.size()) + " png");
            m_customStages.push_back(cs);
        }
        for (auto &[id, st] : byId) {
            stageNote("[stages] map " + id + " (\"" + st.map.name + "\", " + st.mod + "): base " + st.map.base + ", " +
                      std::to_string(st.map.edits.size()) + " edits" +
                      (st.map.copies.empty() ? std::string() : ", " + std::to_string(st.map.copies.size()) + " copies") +
                      (st.map.powerups.empty() ? std::string() : ", " + std::to_string(st.map.powerups.size()) + " power-up places") +
                      (st.map.addPowerUps.empty() ? std::string()
                                                  : ", " + std::to_string(st.map.addPowerUps.size()) + " new power-up places"));
            m_stages.push_back(st);
        }
    }
    // MonsterLongNames (prefix of the .CHR in RST/ and of the files in MON/, lowercase), index = type
    static constexpr const char *kLongNames[] = {"null", "monkey", "robot", "lizard", "shogun", "mantis", "spider", "energy", "lava",
                                                 "dragon", "rock", "alien", "ogre", "assboss", "jelly", "final", nullptr};
};

} // namespace wotm::mods
