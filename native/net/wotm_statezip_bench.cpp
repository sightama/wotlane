// ABOUTME: Times wotm_net_statezip.hpp on saved drop-in states (WOTM_NET_SAVESTATE): pack, and unpack in MatchClient's steps (the longest
// ABOUTME: step is what one network-loop turn waits). Native or built with emcc and run in node. Usage: wotm_statezip_bench <state.raw>...
#include "wotm_net_statezip.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;
    double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
    constexpr size_t kStepBytes = 512u * 1024u;   // MatchClient::kUnpackStepBytes
    constexpr int kRuns = 5;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: wotm_statezip_bench <state.raw>...  (states saved with WOTM_NET_SAVESTATE=<folder>)\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; ++i)
    {
        std::ifstream f(argv[i], std::ios::binary);
        const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!f.good() && !f.eof())
        {
            std::fprintf(stderr, "%s: cannot read\n", argv[i]);
            status = 1;
            continue;
        }
        std::vector<double> packMs, unpackMs, stepMs;
        std::vector<uint8_t> packed;
        bool exact = true;
        for (int run = 0; run < kRuns; ++run)
        {
            auto t = Clock::now();
            packed = wotm_net::statezip::pack(raw);
            packMs.push_back(msSince(t));
            wotm_net::statezip::Unpacker u;
            std::string why;
            t = Clock::now();
            double longest = 0;
            bool ok = u.start(packed.data(), packed.size(), wotm_net::proto::kMaxSnapshot, why);
            for (auto s = wotm_net::statezip::Unpacker::Step::More; ok && s == wotm_net::statezip::Unpacker::Step::More;)
            {
                const auto t0 = Clock::now();
                s = u.step(kStepBytes);
                longest = std::max(longest, msSince(t0));
                ok = s != wotm_net::statezip::Unpacker::Step::Failed;
            }
            unpackMs.push_back(msSince(t));
            stepMs.push_back(longest);
            exact = exact && ok && u.take() == raw;
        }
        const auto median = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
        uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a of the packed bytes: the same on every machine (donors' copies are compared)
        for (const uint8_t c : packed)
            h = (h ^ c) * 0x100000001b3ull;
        std::printf("%s: raw %zu, packed %zu (%.1f%%, hash %016llx); pack %.1f ms, unpack %.1f ms, longest unpack step %.2f ms (medians of %d)%s\n",
                    argv[i], raw.size(), packed.size(), raw.empty() ? 0.0 : 100.0 * packed.size() / raw.size(), static_cast<unsigned long long>(h),
                    median(packMs), median(unpackMs), median(stepMs), kRuns, exact ? "" : "; NOT EXACT");
        if (!exact)
            status = 1;
    }
    return status;
}
