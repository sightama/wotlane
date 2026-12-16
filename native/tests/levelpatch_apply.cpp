// ABOUTME: Applies a level patch to a stage image file with native/wotm_levelpatch.cpp, for tools/levelpatch_golden.py, which compares
// ABOUTME: the result with tools/lvl.py's byte for byte. Writes the image, the arena, optional nets and the log; no game, no window.
#include "wotm_levelpatch.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
constexpr uint32_t kFodderNet = 0x400000u, kPedNet = 0x410000u;
constexpr uint32_t kNetBytes = 0x10u + 0x30u * 256u;

std::vector<uint8_t> readFile(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
bool readFileOk(const std::filesystem::path &path, std::vector<uint8_t> &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return in.good() || in.eof();
}
bool writeFile(const std::string &path, const uint8_t *p, size_t n)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(p), static_cast<std::streamsize>(n));
    return bool(out);
}
std::string up(std::string s)
{
    for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
std::filesystem::path childNoCase(const std::filesystem::path &dir, const std::string &name, bool folder)
{
    std::error_code ec;
    std::filesystem::path best;
    const std::string want = up(name);
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code tec;
        if (up(it->path().filename().string()) != want || !(folder ? it->is_directory(tec) : it->is_regular_file(tec)))
            continue;
        if (best.empty() || it->path().filename().string() > best.filename().string())
            best = it->path();
    }
    return best;
}
}

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        std::fprintf(stderr, "usage: levelpatch_apply <image.bin> <patch.json> <out prefix> [--fodder <bin>] [--ped <bin>] [--props-meta <json>] [--big]\n"
                             "  image.bin: the stage image as linked at 0xA00000 (tools/levelpatch_golden.py writes it)\n"
                             "  writes <prefix>image.bin (same size), <prefix>arena.bin (0x%X up to the arena's top) and <prefix>log.txt\n"
                             "  --big: a 128 MB RAM with the big-map gate active (the arena at 0x%X, 2048 Interactives)\n",
                     wotm::levelpatch::kArena, wotm::levelpatch::kBigArena);
        return 2;
    }
    namespace lp = wotm::levelpatch;
    std::string fodderPath, pedPath, propsMetaPath;
    bool big = false;
    for (int i = 4; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--fodder" && i + 1 < argc) fodderPath = argv[++i];
        else if (a == "--ped" && i + 1 < argc) pedPath = argv[++i];
        else if (a == "--props-meta" && i + 1 < argc) propsMetaPath = argv[++i];
        else if (a == "--big") big = true;
        else { std::fprintf(stderr, "levelpatch_apply: unknown argument %s\n", a.c_str()); return 2; }
    }
    const std::vector<uint8_t> image = readFile(argv[1]);
    const std::vector<uint8_t> text = readFile(argv[2]);
    if (image.empty() || lp::kBase + image.size() > lp::kArena)
    {
        std::fprintf(stderr, "levelpatch_apply: %s is empty or too big for the space under the arena\n", argv[1]);
        return 1;
    }
    wotm::json::Value patch;
    std::string err;
    if (!wotm::json::parse(std::string(text.begin(), text.end()), patch, &err))
    {
        std::fprintf(stderr, "levelpatch_apply: %s: %s\n", argv[2], err.c_str());
        return 1;
    }
    std::vector<uint8_t> ram(size_t(big ? 128u : 64u) << 20);
    std::copy(image.begin(), image.end(), ram.begin() + lp::kBase);
    lp::Options opt;
    opt.bigMap = big;
    opt.ramSize = uint32_t(ram.size());
    if (!fodderPath.empty())
    {
        const std::vector<uint8_t> d = readFile(fodderPath);
        if (d.size() > kNetBytes) { std::fprintf(stderr, "levelpatch_apply: %s too big\n", fodderPath.c_str()); return 1; }
        std::copy(d.begin(), d.end(), ram.begin() + kFodderNet);
        opt.nets.fodder = kFodderNet;
    }
    if (!pedPath.empty())
    {
        const std::vector<uint8_t> d = readFile(pedPath);
        if (d.size() > kNetBytes) { std::fprintf(stderr, "levelpatch_apply: %s too big\n", pedPath.c_str()); return 1; }
        std::copy(d.begin(), d.end(), ram.begin() + kPedNet);
        opt.nets.ped = kPedNet;
    }
    if (!propsMetaPath.empty())
    {
        const std::vector<uint8_t> raw = readFile(propsMetaPath);
        wotm::json::Value meta;
        if (!wotm::json::parse(std::string(raw.begin(), raw.end()), meta, &err) || meta.type != wotm::json::Value::Obj)
        {
            std::fprintf(stderr, "levelpatch_apply: %s: %s\n", propsMetaPath.c_str(), err.c_str());
            return 1;
        }
        if (const auto *s = meta.get("stage"); s && s->type == wotm::json::Value::Str) opt.props.stage = s->s;
        std::filesystem::path modDir;
        if (const auto *m = meta.get("modDir"); m && m->type == wotm::json::Value::Str)
        {
            modDir = m->s;
            opt.props.modName = modDir.filename().string();
            opt.props.readFile = [modDir](const std::string &model, const std::string &file, std::vector<uint8_t> &out) {
                const std::filesystem::path pdir = childNoCase(modDir, "props", true);
                const std::filesystem::path dir = pdir.empty() ? pdir : childNoCase(pdir, model, true);
                const std::filesystem::path fp = dir.empty() ? dir : childNoCase(dir, file, false);
                return !fp.empty() && readFileOk(fp, out);
            };
        }
        if (const auto *tids = meta.get("texIds"); tids && tids->type == wotm::json::Value::Arr)
            for (const auto &v : tids->arr)
                if (v.isNum()) opt.props.texIds.push_back(uint32_t(v.asInt()));
        if (const auto *bins = meta.get("bins"); bins && bins->type == wotm::json::Value::Arr)
            for (size_t i = 0; i < bins->arr.size() && i < 15; ++i)
                if (bins->arr[i].type == wotm::json::Value::Arr && bins->arr[i].arr.size() == 2)
                    opt.props.bins[i] = {uint32_t(bins->arr[i].arr[0].asInt()), uint32_t(bins->arr[i].arr[1].asInt())};
    }
    const lp::Result r = lp::apply(ram.data(), patch, opt);
    const std::string prefix = argv[3];
    std::string log = r.loaded ? "" : "no collision grid in the image: nothing applied\n";
    std::string summary;
    for (const auto &kv : r.stats)
        summary += (summary.empty() ? "" : ", ") + kv.first + " " + std::to_string(kv.second);
    log += "stats: " + summary + "\n";
    for (const std::string &l : r.log)
        log += l + "\n";
    bool ok = writeFile(prefix + "image.bin", ram.data() + lp::kBase, image.size()) &&
              writeFile(prefix + "arena.bin", ram.data() + r.arena, r.arenaTop - r.arena) &&
              writeFile(prefix + "log.txt", reinterpret_cast<const uint8_t *>(log.data()), log.size());
    if (ok && opt.nets.fodder)
        ok = writeFile(prefix + "fodder.bin", ram.data() + kFodderNet, kNetBytes);
    if (ok && opt.nets.ped)
        ok = writeFile(prefix + "ped.bin", ram.data() + kPedNet, kNetBytes);
    if (!ok)
        std::fprintf(stderr, "levelpatch_apply: cannot write %s*\n", prefix.c_str());
    return ok ? 0 : 1;
}
