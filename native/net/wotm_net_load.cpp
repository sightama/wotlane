// ABOUTME: wotm_net_load: a load generator for wotm_server. Bots form lobbies (or join the global world), play lockstep input for a while,
// ABOUTME: leave and join again, and the run prints how long frames waited. Run it while watching the server's CPU (tools/load_server.sh).
#include "wotm_net_load.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace
{
    int usage()
    {
        std::printf("usage: wotm_net_load <host>[:7777] [--groups 1] [--bots 8] [--watchers 0] [--seconds 10] [--rounds 1] [--world] [--match-url <ws://host/match>]\n"
                    "                     [--build <id>] [--wait <seconds>] [--config-file <path>] [--thin] [--ram <MB>] [--drop-in] [--prefix <name>]\n"
                    "  Each group is a lobby of --bots bots (a lobby holds 8) that start a match, play --seconds of input at the match's frame rate and\n"
                    "  leave; --watchers spectators per group watch it from its start (acks only; the frame waits are the members').\n"
                    "  --rounds matches in a row per group, --groups groups at the same time. With --world the bots join the\n"
                    "  global world instead (the server needs --world; --bots up to its seats, one group). --match-url plays the match over a\n"
                    "  WebSocket, as a browser does (the lobby is still TCP on <host>). --build: the build id the bots say (default \"load\";\n"
                    "  a world pinned with --world-build takes only its own). --wait: the longest a frame may take to arrive (default 5;\n"
                    "  more when real games that load the stage play beside the bots). --config-file: the game configuration the bots send\n"
                    "  is the first word of this file, which they wait for (a harness writes the one a real game logged); default \"load\".\n"
                    "  --thin: thin players (HELLO thin=1): each sends a pad sample whenever one is due and waits for no frame; --ram <MB> the game RAM\n"
                    "  its HELLO says (128 plays a big-map world). --drop-in: with --world, a seat in the fight in progress (MATCH join=1) is played,\n"
                    "  the bot saying it is ready until its takeover, instead of leaving for a fresh fight. --prefix: the bots' names start with it\n"
                    "  (default L; two runs into one world need different ones).\n"
                    "  Prints one summary line: matches played and failed, and the frame wait and round trip percentiles. Exit 0 when\n"
                    "  every match ran. The server's own cost is read from the server's machine (tools/load_server.sh).\n");
        return 2;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2 || argv[1][0] == '-')
        return usage();
    wotm_net::load::Options o;
    o.host = argv[1];
    if (const size_t colon = o.host.rfind(':'); colon != std::string::npos)
        o.port = static_cast<uint16_t>(std::atoi(o.host.c_str() + colon + 1)), o.host.resize(colon);
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        const bool hasValue = i + 1 < argc;
        if (a == "--groups" && hasValue)
            o.groups = std::max(1, std::atoi(argv[++i]));
        else if (a == "--bots" && hasValue)
            o.bots = std::clamp(std::atoi(argv[++i]), 1, wotm_net::proto::kMaxSeats);
        else if (a == "--watchers" && hasValue)
            o.watchers = std::clamp(std::atoi(argv[++i]), 0, 64);
        else if (a == "--seconds" && hasValue)
            o.seconds = std::max(1.0, std::atof(argv[++i]));
        else if (a == "--rounds" && hasValue)
            o.rounds = std::max(1, std::atoi(argv[++i]));
        else if (a == "--match-url" && hasValue)
            o.matchUrl = argv[++i];
        else if (a == "--build" && hasValue)
            o.build = argv[++i];
        else if (a == "--config-file" && hasValue)
            o.configFile = argv[++i];
        else if (a == "--wait" && hasValue)
            o.frameWaitMs = std::max(1, std::atoi(argv[++i])) * 1000;
        else if (a == "--thin")
            o.thin = true;
        else if (a == "--ram" && hasValue)
            o.ramMb = std::max(0, std::atoi(argv[++i]));
        else if (a == "--drop-in")
            o.dropIn = true;
        else if (a == "--prefix" && hasValue)
            o.prefix = argv[++i];
        else if (a == "--world")
            o.world = true;
        else
            return usage();
    }
    if (!o.world && o.bots > 8)   // a lobby holds 8 (wotm_net::Server::kMaxLobbyPlayers); more is the world's
    {
        std::fprintf(stderr, "wotm_net_load: --bots past 8 needs --world (a lobby holds 8)\n");
        return 2;
    }
    if (o.world)
        o.groups = 1;
    const wotm_net::load::Result r = wotm_net::load::run(o);
    for (const std::string &f : r.failures)
        std::printf("FAIL  %s\n", f.c_str());
    std::printf("%s  %s\n", r.matchesFailed == 0 && r.matchesStarted > 0 ? "PASS" : "FAIL", wotm_net::load::summary(r, o).c_str());
    return r.matchesFailed == 0 && r.matchesStarted > 0 ? 0 : 1;
}
