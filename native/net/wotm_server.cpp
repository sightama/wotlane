// ABOUTME: wotm_server: dedicated server for wotlane netcode (player-created lobbies with a code and optional password, lockstep matches),
// ABOUTME: no game code; or, with --master, the master server that lists the public ones. Forward the ports in the router (see usage).
#include "wotm_net_master.hpp"
#include "wotm_net_server.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace
{
    std::atomic<bool> g_stop{false};
    void onSignal(int) { g_stop = true; }

    // the first line of a file that holds a secret (a systemd credential), its trailing space cut; false and a message when there is none
    bool readSecret(const char *path, std::string &out)
    {
        std::ifstream f(path);
        std::getline(f, out);
        while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back())))
            out.pop_back();
        if (out.empty())
            std::fprintf(stderr, "wotm_server: nothing in %s\n", path);
        return !out.empty();
    }

    int usage()
    {
        std::printf("usage: wotm_server [--port 7777] [--lobbies 16] [--players 8] [--delay <frames>] [--announce <host>[:7778] [--name <name>]]\n"
                    "                   [--ws-port <port> [--ws-bind 127.0.0.1]] [--diag-dir <folder> [--diag-days 7] [--diag-max-mb 64]]\n"
                    "                   [--world [--world-mods <list>] [--world-build <simulation id>] [--world-wait <seconds>]\n"
                    "                    [--world-rotate <seconds>] [--world-vote <seconds>] [--world-stages <list>]]\n"
                    "                   [--turn-cloudflare-key-file <file> --turn-cloudflare-secret-file <file> [--turn-ttl <seconds>]]\n"
                    "                   [--turn-secret-file <file> --turn-urls <list> [--turn-ttl <seconds>]]\n"
                    "       wotm_server --master [--port 7778]\n"
                    "  --port      TCP (lobby) and UDP (match) port; forward both in the router to play over the internet\n"
                    "              (with --master: the TCP port clients and servers reach the master on)\n"
                    "  --lobbies   how many lobbies can be open at the same time (default 16)\n"
                    "  --players   players per lobby (2 to 8; default 8)\n"
                    "  --delay     fixed input delay in frames (default: from each match's ping)\n"
                    "  --announce  list this server publicly on that master (every 10 s; players then see it with net_lobby.py --browse)\n"
                    "  --name      the name in the public list (letters, digits, - and _; up to 16; default wotlane)\n"
                    "  --ws-port   also take browser players: lobby and match over WebSocket on this TCP port (paths /lobby and /match)\n"
                    "  --ws-bind   the address the WebSocket port listens on (default 127.0.0.1: a web server in front serves HTTPS)\n"
                    "  --diag-dir  write the players' diagnostics reports and the server's view of each player to one file per match in this\n"
                    "              folder (they always go to the journal/stdout as [diag] lines); old files are deleted after --diag-days\n"
                    "              days (default 7) and the oldest beyond --diag-max-mb in all (default 64)\n"
                    "  --world     open the global world: lobby WRLD, always open, no owner, Tsunopolis, its match starts by itself\n"
                    "              --world-wait seconds (default 15) after the first player joins, or when all seats are taken\n"
                    "  --world-mods     the world's modifiers, as in a lobby's list (default glass,grow,kills)\n"
                    "  --world-build    the simulation id the world accepts (default: the first player's, until the world empties)\n"
                    "  --world-rotate   seconds a fight lasts before the world moves to the next city (default 600; 0: never, it stays on Tsunopolis)\n"
                    "  --world-vote     seconds at the end of a fight in which the players vote for the next city (default 60)\n"
                    "  --world-stages   the cities in rotation order, stock stage numbers (default 1,2,4,7,9,11: Midtown Park, Gamblers Gulch,\n"
                    "                   Metro City, Baytown, Tsunopolis, Capitol); the first fight is on Tsunopolis (9)\n"
                    "  --turn-cloudflare-key-file     turn voice chat on with Cloudflare's TURN service as the relay: the TURN key's id, read from\n"
                    "                   this file; --turn-cloudflare-secret-file: the key's secret (its API token), read from that file. The server\n"
                    "                   fetches one credential for every page with curl and renews it at half of --turn-ttl\n"
                    "  --turn-cloudflare-url  the API (default https://rtc.live.cloudflare.com; tests point it at a local stand-in)\n"
                    "  --turn-secret-file  or coturn as the relay: its shared secret (static-auth-secret), read from this file\n"
                    "  --turn-urls      coturn's turn: URLs the pages get, comma-separated (e.g. turn:ws.playwotm.com:3478?transport=udp,\n"
                    "                   turn:ws.playwotm.com:3478?transport=tcp)\n"
                    "  --turn-ttl       seconds a relay credential is good for (default 600)\n"
                    "              Secrets come from files so they never show in the process list. Voice goes through the relay only,\n"
                    "              never peer to peer\n"
                    "  --master    run the master server instead: the list of servers that announce themselves\n");
        return 2;
    }
}

int main(int argc, char **argv)
{
    wotm_net::ServerConfig cfg;
    bool master = false, portGiven = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const bool hasValue = i + 1 < argc;
        if (a == "--port" && hasValue)
        {
            cfg.port = static_cast<uint16_t>(std::atoi(argv[++i]));
            portGiven = true;
        }
        else if (a == "--lobbies" && hasValue)
            cfg.lobbies = std::atoi(argv[++i]);
        else if (a == "--players" && hasValue)
            cfg.maxPlayers = std::atoi(argv[++i]);
        else if (a == "--delay" && hasValue)
            cfg.forcedDelay = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--announce" && hasValue)
        {
            const std::string v = argv[++i];   // host or host:port
            const size_t colon = v.rfind(':');
            cfg.announceHost = v.substr(0, colon);
            if (colon != std::string::npos)
                cfg.announcePort = static_cast<uint16_t>(std::atoi(v.c_str() + colon + 1));
        }
        else if (a == "--name" && hasValue)
        {
            cfg.name = wotm_net::proto::cleanName(argv[++i]);
            if (cfg.name.empty())
                return usage();
        }
        else if (a == "--ws-port" && hasValue)
            cfg.wsPort = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (a == "--ws-bind" && hasValue)
            cfg.wsBind = argv[++i];
        else if (a == "--diag-dir" && hasValue)
            cfg.diagDir = argv[++i];
        else if (a == "--diag-days" && hasValue)
            cfg.diagKeepDays = std::max(1, std::atoi(argv[++i]));
        else if (a == "--diag-max-mb" && hasValue)
            cfg.diagMaxTotalBytes = static_cast<uint64_t>(std::max(1, std::atoi(argv[++i]))) << 20;
        else if (a == "--world")
            cfg.world = true;
        else if (a == "--world-mods" && hasValue)
            cfg.worldMods = argv[++i];
        else if (a == "--world-build" && hasValue)
            cfg.worldBuild = argv[++i];
        else if (a == "--world-wait" && hasValue)
            cfg.worldStartWaitMs = std::max(0, std::atoi(argv[++i])) * 1000;
        else if (a == "--world-rotate" && hasValue)
            cfg.worldRotateMs = std::max(0, std::atoi(argv[++i])) * 1000;
        else if (a == "--world-vote" && hasValue)
            cfg.worldVoteMs = std::max(0, std::atoi(argv[++i])) * 1000;
        else if (a == "--world-stages" && hasValue)
            cfg.worldStages = argv[++i];
        else if (a == "--turn-secret-file" && hasValue)
        {
            if (!readSecret(argv[++i], cfg.turnSecret))
                return 1;
        }
        else if (a == "--turn-cloudflare-key-file" && hasValue)
        {
            if (!readSecret(argv[++i], cfg.cloudflareKeyId))
                return 1;
        }
        else if (a == "--turn-cloudflare-secret-file" && hasValue)
        {
            if (!readSecret(argv[++i], cfg.cloudflareToken))
                return 1;
        }
        else if (a == "--turn-cloudflare-url" && hasValue)
            cfg.cloudflareUrl = argv[++i];
        else if (a == "--turn-urls" && hasValue)
            cfg.turnUrls = argv[++i];
        else if (a == "--turn-ttl" && hasValue)
            cfg.turnTtlS = std::max(60, std::atoi(argv[++i]));
        else if (a == "--master")
            master = true;
        else
            return usage();
    }
    if (cfg.turnSecret.empty() != cfg.turnUrls.empty())
    {
        std::fprintf(stderr, "wotm_server: voice needs both --turn-secret-file and --turn-urls\n");
        return 1;
    }
    if (cfg.cloudflareKeyId.empty() != cfg.cloudflareToken.empty())
    {
        std::fprintf(stderr, "wotm_server: Cloudflare TURN needs both --turn-cloudflare-key-file and --turn-cloudflare-secret-file\n");
        return 1;
    }
    if (!cfg.cloudflareKeyId.empty() && !cfg.turnSecret.empty())
    {
        std::fprintf(stderr, "wotm_server: one relay: Cloudflare TURN or --turn-secret-file, not both\n");
        return 1;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::string err;
    if (master)
    {
        wotm_net::MasterConfig mc;
        if (portGiven)
            mc.port = cfg.port;
        wotm_net::Master m(mc);
        if (!m.start(err))
        {
            std::fprintf(stderr, "wotm_server: %s\n", err.c_str());
            return 1;
        }
        while (!g_stop)
            m.poll(5);
        std::printf("[master] shut down\n");
        return 0;
    }
    wotm_net::Server server(cfg);
    if (!server.start(err))
    {
        std::fprintf(stderr, "wotm_server: %s\n", err.c_str());
        return 1;
    }
    while (!g_stop)
        server.poll(server.idle() ? wotm_net::Server::kIdleWaitMs : wotm_net::Server::kBusyWaitMs);
    std::printf("[server] shut down\n");
    return 0;
}
