// ABOUTME: The index of mod PNG textures: which PNG stands in for a game texture (FILE, rtx, texId), built from the mods registry.
// ABOUTME: No raylib (wotm_texmods.hpp decodes the PNGs), so the unit tests drive it. Naming rules: wotm_texmods.hpp, MODS.md.
#pragma once
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "wotm_mods.hpp"

namespace wotm::texmods {

struct Png {
    std::string host;   // file on the PC
    std::string mod;    // mod folder
    std::string rel;    // path inside the mod (for the log)
};

class Index {
public:
    static Index &get() { static Index i(mods::Registry::get()); return i; }
    explicit Index(const mods::Registry &reg) : m_reg(reg) {}

    // (FILE, rtx, texId) -> PNG. Built on the first lookup, after the mods/ scan (Registry::scan). Read on the window thread while
    // add() runs on the EE thread: every access takes m_m, and the Png a caller got stays valid and unchanged (add retires a
    // replaced entry instead of rewriting or freeing it).
    const Png *find(const std::string &stem, bool rtx, uint32_t texId) {
        std::lock_guard<std::mutex> lk(m_m);
        buildLocked();
        const auto it = m_png.find(Key{upper(stem), rtx, texId});
        return it == m_png.end() ? nullptr : &it->second;
    }
    bool empty() {
        std::lock_guard<std::mutex> lk(m_m);
        buildLocked();
        return m_png.empty();
    }
    // A skin PNG registered after boot (Registry::addSkin): same naming rules as the build's skin loop. Replaces the entry of the
    // same (stem, rtx, texId), so an overwritten skin's new PNG wins.
    void add(const mods::SkinPng &sp) {
        std::lock_guard<std::mutex> lk(m_m);
        buildLocked();
        addSkinPngLocked(sp);
    }
    // A skin saved again (the character creator's overwrite): every entry of `stem` ("LIZARD4") is retired, never freed (a find()
    // caller may still hold its Png), then `pngs` (the registry's skinPngs() of that stem) go in. A texture the new save dropped
    // has no entry left, so the base costume's own texture serves. Bumps gen(): window-thread caches of decoded textures for that
    // costume (the selection's models) reload.
    void replaceSkin(const std::string &stem, const std::vector<mods::SkinPng> &pngs) {
        {
            std::lock_guard<std::mutex> lk(m_m);
            buildLocked();
            const std::string up = upper(stem);
            // every entry of the stem, including another mod's PNG named for it (a fixed name for a run-time costume index: nonsense)
            for (auto it = m_png.begin(); it != m_png.end();) {
                const auto next = std::next(it);
                if (it->first.stem == up) m_retired.push_back(m_png.extract(it));
                it = next;
            }
            for (const mods::SkinPng &sp : pngs) addSkinPngLocked(sp);
        }
        m_gen.fetch_add(1, std::memory_order_release);
    }
    // Bumped by every replaceSkin and every applyLate that added a texture: a cache of textures decoded through find() compares
    // it and drops what it holds when it changed
    uint32_t gen() const { return m_gen.load(std::memory_order_acquire); }

    // "lizard0_t0004.png" -> (LIZARD0, false, 4); "shell_rtx_t0012.png" -> (SHELL, true, 12)
    static bool parseName(const std::string &file, std::string &stem, bool &rtx, uint32_t &id) {
        return mods::textureName(file, stem, rtx, id);
    }

    // "<mod>/<path in the mod>" that receive takes: inside an enabled mod folder (no '_' or '.' first), no "." or ".." part, a
    // texture by mods::isTextureFile
    static bool receivable(const std::string &rel) {
        const size_t slash = rel.find('/');
        if (rel.empty() || rel[0] == '/' || slash == std::string::npos || slash == 0 || rel[0] == '_' || rel[0] == '.') return false;
        for (const std::filesystem::path &part : std::filesystem::path(rel))
            if (part == ".." || part == ".") return false;
        return mods::isTextureFile(rel.substr(slash + 1));
    }

    // A PNG texture the page hands over after the game started (the browser's built-in mods: web/builtin_mods.js leaves them for
    // after an online fight's first frame). `rel` (receivable) is inside `modsDir`. Writes the bytes there unless the file already
    // holds as many, and keeps the texture for applyLate. false: refused (nothing written) or the write failed.
    bool receive(const std::filesystem::path &modsDir, const std::string &rel, const uint8_t *data, size_t len) {
        namespace fs = std::filesystem;
        if (!receivable(rel)) return false;
        const size_t slash = rel.find('/');
        const fs::path host = modsDir / fs::path(rel);
        std::error_code ec;
        if (fs::file_size(host, ec) != len || ec) {
            fs::create_directories(host.parent_path(), ec);
            std::ofstream out(host, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char *>(data), std::streamsize(len));
            if (!out) {
                std::fprintf(stderr, "[mods] %s: could not write the texture\n", rel.c_str());
                return false;
            }
        }
        std::lock_guard<std::mutex> lk(m_m);
        m_late.push_back({host.string(), rel.substr(0, slash), rel.substr(slash + 1)});
        return true;
    }

    // Makes the textures receive() kept findable. Scene::invalidate calls it when a level changes, with its caches of decoded
    // textures cleared, so a texture first drawn as the original is drawn again from the PNG and a fight never decodes anything again
    // on its frame. Bumps gen() when one went in (the selection's model caches); false: none was waiting.
    bool applyLate() {
        {
            std::lock_guard<std::mutex> lk(m_m);
            if (m_late.empty()) return false;
            buildLocked();
            for (const Png &p : m_late) {
                std::string stem; bool rtx = false; uint32_t id = 0;
                if (!parseName(p.rel.substr(p.rel.find_last_of('/') + 1), stem, rtx, id)) continue;
                const Key k{stem, rtx, id};
                if (const auto it = m_png.find(k); it != m_png.end()) m_retired.push_back(m_png.extract(it));
                m_png.emplace(k, p);
            }
            std::fprintf(stderr, "[mods] %zu PNG texture(s) arrived\n", m_late.size());
            m_late.clear();
        }
        m_gen.fetch_add(1, std::memory_order_release);
        return true;
    }

private:
    const mods::Registry &m_reg;
    struct Key {
        std::string stem; bool rtx; uint32_t id;
        bool operator<(const Key &o) const { return stem != o.stem ? stem < o.stem : rtx != o.rtx ? rtx < o.rtx : id < o.id; }
    };
    std::mutex m_m;   // m_png, m_retired, m_built, m_late
    std::map<Key, Png> m_png;
    std::vector<std::map<Key, Png>::node_type> m_retired;   // replaced entries: a find() caller may still be reading one
    std::vector<Png> m_late;   // received textures waiting for applyLate
    bool m_built = false;
    std::atomic<uint32_t> m_gen{0};

    static std::string upper(std::string s) {
        for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
        return s;
    }
    // Skin PNGs (mods/<mod>/skins/<folder>/): the number in the name counts, the file is the skin's costume's. Accepts the name from
    // the base costume's export ("lizard1_t0004.png", "lizard1_rtx_t0011.png") or just "t0004.png"/"rtx_t0011.png".
    void addSkinPngLocked(const mods::SkinPng &sp) {
        const std::string base = sp.host.filename().string();
        std::string stem; bool rtx = false; uint32_t id = 0;
        if (!parseName(base, stem, rtx, id) && !parseName("X_" + base, stem, rtx, id)) {
            std::fprintf(stderr, "[mods] png %s: name without _tNNNN, ignored\n", sp.rel.c_str());
            return;
        }
        if (upper(base).rfind("RTX_T", 0) == 0) rtx = true;
        const Key k{sp.stem, rtx, id};
        Png p{sp.host.string(), sp.mod, sp.rel};
        if (const auto it = m_png.find(k); it != m_png.end()) {
            if (it->second.host == p.host && it->second.mod == p.mod && it->second.rel == p.rel) return;
            m_retired.push_back(m_png.extract(it));
        }
        m_png.emplace(k, std::move(p));
    }
    void buildLocked() {
        const mods::Registry &reg = m_reg;
        if (m_built || !reg.ready()) return;
        m_built = true;
        for (const auto &[rel, f] : reg.textures()) {
            const std::string base = rel.substr(rel.find_last_of('/') + 1);
            std::string stem; bool rtx = false; uint32_t id = 0;
            if (!parseName(base, stem, rtx, id)) continue;
            Png &p = m_png[Key{stem, rtx, id}];
            if (!p.host.empty())
                std::fprintf(stderr, "[mods] png %s: %s/%s overrides %s/%s\n", base.c_str(), f.mod.c_str(), rel.c_str(), p.mod.c_str(), p.rel.c_str());
            p.host = f.host.string();
            p.mod = f.mod;
            p.rel = rel;
        }
        for (const mods::SkinPng &sp : reg.skinPngs()) addSkinPngLocked(sp);
        for (const mods::SkinPng &sp : reg.stagePngs()) addSkinPngLocked(sp);
        // Portrait of custom monsters ("portrait" in monster.json): the image in the .RTX of the costume they use
        for (const mods::Custom &cu : reg.customs()) {
            if (cu.portrait.empty() || cu.portraitTex < 0) continue;
            Png &p = m_png[Key{upper(cu.prefix + std::to_string(cu.costume)), true, uint32_t(cu.portraitTex)}];
            p.host = cu.portrait.string();
            p.mod = cu.mod;
            std::error_code ec;   // path inside the mod, for the log
            p.rel = std::filesystem::relative(cu.portrait, cu.dir.parent_path().parent_path(), ec).generic_string();
            if (ec || p.rel.empty()) p.rel = cu.portrait.filename().string();
        }
        if (!m_png.empty()) std::fprintf(stderr, "[mods] %zu PNG texture(s)\n", m_png.size());
    }
};

} // namespace wotm::texmods
