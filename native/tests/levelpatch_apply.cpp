// ABOUTME: Applies a level patch to a stage image file with native/wotm_levelpatch.cpp, for tools/levelpatch_golden.py, which compares
// ABOUTME: the result with tools/lvl.py's byte for byte. Writes the image, the arena and the log; no game, no window.
#include "wotm_levelpatch.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
std::vector<uint8_t> readFile(const char *path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
bool writeFile(const std::string &path, const uint8_t *p, size_t n)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(p), static_cast<std::streamsize>(n));
    return bool(out);
}
}

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        std::fprintf(stderr, "usage: levelpatch_apply <image.bin> <patch.json> <out prefix>\n"
                             "  image.bin: the stage image as linked at 0xA00000 (tools/levelpatch_golden.py writes it)\n"
                             "  writes <prefix>image.bin (same size), <prefix>arena.bin (0x%X up to the arena's top) and <prefix>log.txt\n",
                     wotm::levelpatch::kArena);
        return 2;
    }
    namespace lp = wotm::levelpatch;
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
    std::vector<uint8_t> ram(64u << 20);
    std::copy(image.begin(), image.end(), ram.begin() + lp::kBase);
    const lp::Result r = lp::apply(ram.data(), patch);
    const std::string prefix = argv[3];
    std::string log = r.loaded ? "" : "no collision grid in the image: nothing applied\n";
    std::string summary;
    for (const auto &kv : r.stats)
        summary += (summary.empty() ? "" : ", ") + kv.first + " " + std::to_string(kv.second);
    log += "stats: " + summary + "\n";
    for (const std::string &l : r.log)
        log += l + "\n";
    const bool ok = writeFile(prefix + "image.bin", ram.data() + lp::kBase, image.size()) &&
                    writeFile(prefix + "arena.bin", ram.data() + lp::kArena, r.arenaTop - lp::kArena) &&
                    writeFile(prefix + "log.txt", reinterpret_cast<const uint8_t *>(log.data()), log.size());
    if (!ok)
        std::fprintf(stderr, "levelpatch_apply: cannot write %s*\n", prefix.c_str());
    return ok ? 0 : 1;
}
