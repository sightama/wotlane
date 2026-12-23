// ABOUTME: Load generator for wotm_server: groups of bots that form lobbies (or join the global world), play real lockstep input at the
// ABOUTME: match's rate, leave and come back. Collects how long each frame waited, so a server's capacity can be sized before players come.
#pragma once

#include "wotm_net_client.hpp"
#include "wotm_net_proto.hpp"
#include "wotm_net_socket.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wotm_net::load
{
    struct Options
    {
        std::string host = "127.0.0.1";
        uint16_t port = proto::kDefaultPort;
        std::string matchUrl;     // "": the match over ENet on host:port; else this ws:// or wss:// URL (what a browser uses)
        int groups = 1;           // lobbies at the same time (with `world`: bots in the world, one group, up to its seats)
        int bots = 8;             // bots per group
        int watchers = 0;         // spectators per group (WATCH before the start): they get every frame and send acks only
        double seconds = 10;      // each match lasts this long once it started
        int rounds = 1;           // matches each group plays one after the other (bots leave and join again between them)
        bool world = false;       // join the global world (wotm_server --world) instead of forming private lobbies
        std::string build = "load";   // the build id it says (a world pinned with --world-build takes only its own)
        int frameWaitMs = 5000;       // the longest a frame may take to arrive (real games loading a stage take longer)
        std::string configFile;       // "": the game configuration "load"; else wait until this file holds the fight's (beside real games)
        bool thin = false;            // thin players (HELLO thin=1): a pad sample whenever one is due, no game, no frame waits
        int ramMb = 0;                // the game RAM the HELLO says (ram=<MB>; 0: none, a 64 MB game): 128 plays a big-map world
        bool dropIn = false;          // with world: a seat in the fight in progress (MATCH join=1) is played, not left for a fresh fight
        std::string prefix = "L";     // the bots' names start with it (two runs at once into one world need different ones)
    };

    struct Result
    {
        int matchesStarted = 0, matchesFailed = 0;
        uint64_t frames = 0;               // frames played, summed over bots
        uint64_t watcherFrames = 0;        // frames the watchers got, summed over watchers
        std::vector<double> waitMs;        // per frame per bot: how long waitFrame blocked (the lockstep stall)
        std::vector<uint32_t> rttMs;       // each bot's round trip at the end of its match
        double nominalHz = 0;              // the frame rate the match asks for
        std::vector<double> rateHz;        // per match: the rate it really ran at (frames over the time the loop took)
        std::vector<std::string> failures;
    };

    inline double percentile(std::vector<double> v, double q)
    {
        if (v.empty())
            return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())))];
    }

    // a bot's buttons at frame `f` (active low): varied, so the server relays real changes, but never Start or Select (a seat of 1 to 4
    // pressing Start pauses everyone's fight; a real client turns its own Start into the personal pause and sends none)
    inline uint16_t buttonsOf(uint32_t f)
    {
        constexpr uint16_t kStartSelect = 0x0009;
        return static_cast<uint16_t>((0xFFFFu & ~(f * 2654435761u >> 8)) | kStartSelect);
    }

    namespace detail
    {
        constexpr int kMonsters[8] = {1, 2, 3, 4, 5, 7, 8, 9};   // eight playable species (wotm_monsters.hpp)

        inline std::string readUntil(LineSocket &s, const std::string &prefix, int ms)
        {
            std::string line;
            while (s.readLine(line, ms))
                if (line.rfind(prefix, 0) == 0 || line.rfind("ERROR", 0) == 0)
                    return line;
            return {};
        }

        struct Bot
        {
            LineSocket lobby;
            std::string name;
            bool watcher = false;
            std::map<std::string, std::string> match;
        };

        // The group joins the world all at once. The world may still hold the last round's fight until it notices every bot left: then
        // it is busy, or it seats bots as mid-fight joiners (MATCH ... join=1), which a load bot doesn't play; either way the whole group
        // leaves and tries again shortly. Returns "" or why it failed
        // the game configuration the bots send: "load", or the first word of Options::configFile once someone wrote it (up to the
        // frame wait); "" when it never came
        inline std::string configOf(const Options &o)
        {
            if (o.configFile.empty())
                return "load";
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(o.frameWaitMs);
            while (std::chrono::steady_clock::now() < until)
            {
                std::string hash;
                if (std::ifstream(o.configFile) >> hash; !hash.empty())
                    return hash;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            return {};
        }

        inline std::string joinWorld(const Options &o, std::vector<std::unique_ptr<Bot>> &bots)
        {
            for (int attempt = 0; attempt < 50; ++attempt)
            {
                for (size_t i = 0; i < bots.size(); ++i)
                    bots[i]->lobby.sendLine(bots[i]->watcher ? "WATCH " + std::string(proto::kWorldCode) + " " + bots[i]->name
                                                             : "JOIN " + std::string(proto::kWorldCode) + " " + bots[i]->name + " " + std::to_string(detail::kMonsters[i % 8]));
                std::vector<bool> joined(bots.size(), false);
                bool again = false;
                for (size_t i = 0; i < bots.size(); ++i)
                {
                    const std::string reply = readUntil(bots[i]->lobby, "JOINED", 5000);
                    joined[i] = reply.rfind("JOINED", 0) == 0;
                    if (reply.rfind("ERROR world-busy", 0) == 0)
                        again = true;
                    else if (!joined[i])
                        return bots[i]->name + ": " + (reply.empty() ? "no answer to its join" : reply);
                }
                for (size_t i = 0; i < bots.size() && !again; ++i)
                {
                    const std::string line = readUntil(bots[i]->lobby, "MATCH", 60000);
                    if (line.rfind("MATCH", 0) != 0)
                        return bots[i]->name + ": no MATCH line" + (line.empty() ? "" : " (" + line + ")");
                    bots[i]->match = proto::keyValues(proto::words(line));
                    again = bots[i]->match.count("join") != 0 && !o.dropIn;   // (with dropIn a seat in the fight in progress is played)
                }
                if (!again)
                    return {};
                for (size_t i = 0; i < bots.size(); ++i)
                    if (joined[i])
                    {
                        bots[i]->match.clear();
                        bots[i]->lobby.sendLine("LEAVE");
                        readUntil(bots[i]->lobby, "LEFT", 5000);
                    }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            return "the world stayed busy";
        }

        // every bot says HELLO and ends up with its MATCH line; returns "" or why it failed
        inline std::string formMatch(const Options &o, std::vector<std::unique_ptr<Bot>> &bots, int group, int round)
        {
            std::string code;
            for (size_t i = 0; i < bots.size(); ++i)
            {
                Bot &b = *bots[i];
                b.name = o.prefix + std::to_string(group) + "r" + std::to_string(round) + (b.watcher ? "w" : "n") + std::to_string(i);
                if (!b.lobby.connect(o.host, o.port, 5000))
                    return "can't connect to " + o.host + ":" + std::to_string(o.port);
                const bool wire = o.world || o.watchers > 0 || o.thin || o.ramMb > 0;   // WATCH, thin=1 and ram= need the lobby's wire level
                b.lobby.sendLine("HELLO " + std::to_string(proto::kProtocol) + " " + o.build + (wire ? " wire=" + std::to_string(proto::kWire) : "") +
                                 (o.thin ? " thin=1" : "") + (o.ramMb > 0 ? " ram=" + std::to_string(o.ramMb) : ""));
                if (readUntil(b.lobby, "WELCOME", 5000).rfind("WELCOME", 0) != 0)
                    return b.name + ": no WELCOME";
                if (o.world)
                    continue;
                const int monster = detail::kMonsters[i % 8];
                if (i == 0)
                    b.lobby.sendLine("CREATE Load " + b.name + " " + std::to_string(monster));
                else if (b.watcher)
                    b.lobby.sendLine("WATCH " + code + " " + b.name);
                else
                    b.lobby.sendLine("JOIN " + code + " " + b.name + " " + std::to_string(monster));
                const std::string reply = readUntil(b.lobby, i == 0 ? "CREATED" : "JOINED", 5000);
                if (reply.rfind("CREATED ", 0) == 0)
                    code = reply.substr(8);
                else if (reply.rfind("JOINED", 0) != 0)
                    return b.name + ": " + (reply.empty() ? "no answer to its join" : reply);
            }
            if (o.world)
                return joinWorld(o, bots);
            bots[0]->lobby.sendLine("START");
            for (auto &b : bots)
            {
                const std::string line = readUntil(b->lobby, "MATCH", 5000);
                if (line.rfind("MATCH", 0) != 0)
                    return b->name + ": no MATCH line" + (line.empty() ? "" : " (" + line + ")");
                b->match = proto::keyValues(proto::words(line));
            }
            return {};
        }

        // plays one match of `seconds` with every bot of the group, driven by this thread at the match's frame rate
        inline void playGroup(const Options &o, int group, int round, Result &r, std::mutex &mu)
        {
            std::vector<std::unique_ptr<Bot>> bots;   // the members first, then the watchers
            for (int i = 0; i < o.bots + o.watchers; ++i)
            {
                bots.push_back(std::make_unique<Bot>());
                bots.back()->watcher = i >= o.bots;
            }
            auto fail = [&](const std::string &why) {
                std::lock_guard<std::mutex> lk(mu);
                ++r.matchesFailed;
                r.failures.push_back("group " + std::to_string(group) + " round " + std::to_string(round) + ": " + why);
            };
            if (const std::string why = formMatch(o, bots, group, round); !why.empty())
                return fail(why);
            const std::string config = configOf(o);
            if (config.empty())
                return fail("no game configuration in " + o.configFile + " within the frame wait");
            std::vector<std::unique_ptr<MatchClient>> clients;
            for (auto &b : bots)
            {
                clients.push_back(std::make_unique<MatchClient>());
                ClientConfig c;
                c.host = o.matchUrl.empty() ? o.host : o.matchUrl;
                c.port = o.port;
                c.token = b->match["token"];
                c.buildId = o.build;
                c.configHash = config;
                c.name = b->name;
                c.bots = proto::seatList(b->match["bots"], std::atoi(b->match["players"].c_str()));
                c.watch = b->match["watch"] == "1";
                c.lateJoin = b->match["join"] == "1";
                c.clock = o.thin && b->match["clock"] == "1";   // thin bots propose on the server clock (their samples go out only then: sampleDue)
                std::string err;
                if (!clients.back()->start(c, err))
                    return fail(b->name + ": " + err);
            }
            for (auto &c : clients)
                if (!c->waitStarted(std::max(20000, o.frameWaitMs)))
                    return fail("the match did not start: " + c->message());
            if (o.thin)   // thin players: a sample whenever one is due for --seconds; a mid-fight joiner says it is ready until its takeover
            {
                const auto t0 = std::chrono::steady_clock::now();
                const auto end = t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(o.seconds));
                // a joiner says it is ready each 15 frames it moves on, and every 250 ms while it does not, until its takeover
                std::vector<uint32_t> readyAt(clients.size(), MatchClient::kNoFrame);
                std::vector<std::chrono::steady_clock::time_point> readySaid(clients.size());
                std::vector<uint32_t> samples(clients.size(), 0u);   // each bot's samples sent (a watcher sends none)
                while (std::chrono::steady_clock::now() < end)
                {
                    bool any = false;
                    const auto now = std::chrono::steady_clock::now();
                    for (size_t i = 0; i < clients.size(); ++i)
                    {
                        MatchClient &c = *clients[i];
                        if (c.status() != MatchClient::Status::Running)
                            return fail(bots[i]->name + ": " + c.message());
                        if (bots[i]->watcher)
                            continue;
                        if (bots[i]->match["join"] == "1" && c.takeoverFrame() == MatchClient::kNoFrame &&
                            (c.firstMissing() / 15u != readyAt[i] || now - readySaid[i] >= std::chrono::milliseconds(250)))
                            c.ready(c.firstMissing()), readyAt[i] = c.firstMissing() / 15u, readySaid[i] = now;
                        if (!c.sampleDue())
                            continue;
                        PadState s;
                        s.buttons = buttonsOf(samples[i]++);
                        c.pushSample(s);
                        any = true;
                    }
                    if (!any)
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                std::lock_guard<std::mutex> lk(mu);
                ++r.matchesStarted;
                for (const uint32_t n : samples)
                    r.frames += n;
                for (auto &c : clients)
                    r.rttMs.push_back(c->rttMs());
                return;
            }
            const int step = std::max(1, std::atoi(bots[0]->match["step"].c_str()));
            const auto frame = std::chrono::microseconds(static_cast<long long>(proto::frameMs(step) * 1000));
            const uint32_t frames = static_cast<uint32_t>(o.seconds * 1000.0 / proto::frameMs(step));
            std::vector<double> waits;   // the members' only
            uint64_t watched = 0;
            const auto t0 = std::chrono::steady_clock::now();
            uint32_t played = 0;
            for (uint32_t f = 0; f < frames; ++f)
            {
                std::this_thread::sleep_until(t0 + frame * f);
                PadState s;
                s.buttons = buttonsOf(f);
                for (auto &c : clients)
                    c->pushSample(s);
                for (size_t i = 0; i < clients.size(); ++i)
                {
                    const auto w0 = std::chrono::steady_clock::now();
                    if (!clients[i]->waitFrame(f, o.frameWaitMs))
                        return fail(bots[i]->name + ": frame " + std::to_string(f) + " never arrived (" + clients[i]->message() + ")");
                    if (bots[i]->watcher)
                        ++watched;
                    else
                        waits.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count());
                }
                ++played;
            }
            std::lock_guard<std::mutex> lk(mu);
            ++r.matchesStarted;
            r.frames += static_cast<uint64_t>(played) * static_cast<uint64_t>(o.bots);
            r.watcherFrames += watched;
            r.nominalHz = 1000.0 / proto::frameMs(step);
            r.rateHz.push_back((played > 1 ? played - 1 : 0) / std::max(1e-3, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()));
            r.waitMs.insert(r.waitMs.end(), waits.begin(), waits.end());
            for (size_t i = 0; i < clients.size(); ++i)
                if (!bots[i]->watcher)
                    r.rttMs.push_back(clients[i]->rttMs());
        }
    }

    // why these options cannot run (empty: they can): a lobby holds 8 bots, more is the world's; only a thin bot says it is ready, so a
    // drop-in needs --thin
    inline std::string optionsError(const Options &o)
    {
        if (!o.world && o.bots > 8)
            return "--bots past 8 needs --world (a lobby holds 8)";
        if (o.dropIn && !o.thin)
            return "--drop-in needs --thin (only a thin bot says it is ready for its takeover)";
        return {};
    }

    // groups play in parallel (one thread each); each plays `rounds` matches, its bots leaving between them
    inline Result run(const Options &o)
    {
        Result r;
        std::mutex mu;
        std::vector<std::thread> threads;
        for (int g = 0; g < o.groups; ++g)
            threads.emplace_back([&, g] {
                for (int round = 0; round < o.rounds; ++round)
                    detail::playGroup(o, g, round, r, mu);
            });
        for (std::thread &t : threads)
            t.join();
        return r;
    }

    inline std::string summary(const Result &r, const Options &o)
    {
        char rate[96] = "n/a";
        if (!r.rateHz.empty() && r.nominalHz > 0)
        {
            const double slowest = *std::min_element(r.rateHz.begin(), r.rateHz.end());
            std::snprintf(rate, sizeof rate, "min %.1f of %.1f Hz (%.1f%%)", slowest, r.nominalHz, 100.0 * slowest / r.nominalHz);
        }
        char buf[640];
        std::snprintf(buf, sizeof buf,
                      "%d match(es) played, %d failed; %llu bot-frames; frame wait ms p50 %.1f p95 %.1f p99 %.1f max %.1f; "
                      "round trip ms p50 %.0f max %.0f; frame rate %s (%d group(s) x %d bot(s)%s, %.0f s, %s)",
                      r.matchesStarted, r.matchesFailed, static_cast<unsigned long long>(r.frames), percentile(r.waitMs, 0.50),
                      percentile(r.waitMs, 0.95), percentile(r.waitMs, 0.99), percentile(r.waitMs, 1.0),
                      percentile(std::vector<double>(r.rttMs.begin(), r.rttMs.end()), 0.50),
                      percentile(std::vector<double>(r.rttMs.begin(), r.rttMs.end()), 1.0), rate, o.groups, o.bots,
                      o.watchers > 0 ? (" + " + std::to_string(o.watchers) + " watcher(s)").c_str() : "", o.seconds,
                      o.world ? "world" : "private lobbies");
        return buf;
    }
}
