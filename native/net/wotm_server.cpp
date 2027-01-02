// ABOUTME: wotm_server: dedicated server for wotlane netcode (player-created lobbies with a code and optional password, lockstep matches),
// ABOUTME: no game code; or --master (lists the public ones) or --copy-host (runs a server's copies). Forward the ports in the router (see usage).
#include "wotm_copy_host.hpp"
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
#include <thread>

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

    constexpr uint16_t kCopyPort = 7779;   // the copy hosts' port when --copy-listen and --copy-host name none

    // "<host>[:<port>]" with a port from 1 to 65535 (`port` keeps its value when none is given); false for anything else
    bool hostPort(const std::string &v, std::string &host, uint16_t &port)
    {
        const size_t colon = v.rfind(':');
        host = v.substr(0, colon);
        if (host.empty())
            return false;
        if (colon == std::string::npos)
            return true;
        const std::string p = v.substr(colon + 1);
        if (p.empty() || p.size() > 5u || p.find_first_not_of("0123456789") != std::string::npos || std::atoi(p.c_str()) < 1 ||
            std::atoi(p.c_str()) > 65535)
            return false;
        port = static_cast<uint16_t>(std::atoi(p.c_str()));
        return true;
    }

    int usage()
    {
        std::printf("usage: wotm_server [--port 7777] [--lobbies 16] [--players 8] [--delay <frames>] [--announce <host>[:7778] [--name <name>]]\n"
                    "                   [--ws-port <port> [--ws-bind 127.0.0.1]] [--diag-dir <folder> [--diag-days 7] [--diag-max-mb 64]]\n"
                    "                   [--world [--world-mods <list>] [--world-build <simulation id>] [--world-wait <seconds>]\n"
                    "                    [--world-rotate <seconds>] [--world-vote <seconds>] [--world-stages <list>] [--world-monsters <8-16>]\n"
                    "                    [--world-idle <minutes>] [--world-bots] [--world-park-seats] [--world-bigmap-monsters <17-30> [--world-bigmap-seats <17-30>]]]\n"
                    "                   [--spectators 8] [--spectate-delay <seconds>]\n"
                    "                   [--sim-exe <wotm> --sim-elf <SCUS_971.97> --sim-iso <iso> [--sim-log <folder>] [--sim-env NAME=value]...\n"
                    "                    [--server-clock [--rollback-defer <1-3>] [--clock-own-start] [--private-clock]] [--thin-stream [--thin-pace]] [--copy-stall-keeps-seats]\n"
                    "                    [--copy-restart] [--state-at-fight] [--test-drop-promote] [--test-step-at <frame>] [--no-step-switch]]\n"
                    "                   [--copy-secret-file <file> --copy-listen <internal IP>[:7779] [--copy-wake <script> [--copy-wake-idle <minutes>]]]\n"
                    "                   [--turn-secret-file <file> --turn-urls <list> [--turn-ttl <seconds>] [--voice-mints-per-address <n>]]\n"
                    "       wotm_server --master [--port 7778]\n"
                    "       wotm_server --copy-host <server internal IP>[:7779] --copy-secret-file <file> --sim-exe <wotm> --sim-elf <SCUS_971.97>\n"
                    "                   --sim-iso <iso> [--sim-log <folder>] [--copy-host-idle <minutes> --copy-host-idle-command <command>]\n"
                    "  --port      TCP (lobby) and UDP (match) port; forward both in the router to play over the internet\n"
                    "              (with --master: the TCP port clients and servers reach the master on)\n"
                    "  --lobbies   how many lobbies can be open at the same time (default 16)\n"
                    "  --players   players per lobby (2 to 8; default 8); with --world and --world-build the world's seats go up to 16\n"
                    "              (seats past 8 are pad AIs of a big fight: every client needs a build with 16 controllers)\n"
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
                    "  --bigmap-stages  stock stage numbers whose level patch asks for the big map (tools/bigmap_stages.py <mods folder>\n"
                    "                   lists them): only a game with 128 MB (HELLO ram=128) plays or watches one; the world moves off one\n"
                    "                   nobody in it can play, and a lobby refuses it while a member's game has 64 MB (default none)\n"
                    "  --world-build    the simulation id the world accepts (default: the first player's, until the world empties)\n"
                    "  --world-rotate   seconds a fight lasts before the world moves to the next city (default 600; 0: never, it stays on Tsunopolis)\n"
                    "  --world-vote     seconds at the end of a fight in which the players vote for the next city (default 60)\n"
                    "  --world-monsters monsters in a world fight, 8 (default) to 16: past the seats, the game's own AIs, at most 12 AIs in all\n"
                    "                   (8 seats and 16 is 4 players and 12 AIs in the game; 2 seats hold 14). Past 8 it needs\n"
                    "                   --world-build, a build with the big-fight tables\n"
                    "  --world-bigmap-monsters monsters in a world fight on a big-map stage (--bigmap-stages) whose players all draw the copy's\n"
                    "                   stream (thin), 17 to 30: the game's own AIs past slot 16 (WOTM_PAST16), a player or spectator whose game\n"
                    "                   would run it refused while it lasts. Off by default; needs --world, --world-build, --bigmap-stages,\n"
                    "                   --server-clock and --thin-stream (the server refuses to start without them, or on a value it can't read)\n"
                    "  --world-bigmap-seats such a fight's seats, 17 to 30 (at most --world-bigmap-monsters), when its members all know seats past\n"
                    "                   16: the AIs past the world's seats are bots a thin joiner can take. Off by default\n"
                    "  --world-stages   the cities in rotation order, stock stage numbers (default 1,2,4,7,9,11: Midtown Park, Gamblers Gulch,\n"
                    "                   Metro City, Baytown, Tsunopolis, Capitol); the first fight is on Tsunopolis (9)\n"
                    "  --world-idle     minutes a world player or watcher may do nothing (no press in a fight, no chat, vote or monster\n"
                    "                   change) before it is taken out, never during a running fight (default 30; 0: never)\n"
                    "  --world-bots     a countdown starts with bots on (the empty seats are bots unless its starter turns them off); by\n"
                    "                   default it starts with bots off and only the humans fight unless the starter turns bots on\n"
                    "  --world-park-seats  a bots-off fight seats every place and parks the free ones (hidden, out of the fight) until a\n"
                    "                   player takes one: a joiner drops in with no restart (needs every member at wire 13)\n"
                    "  --spectators     watchers a lobby takes at most (WATCH; default 8, at most 223); 0 refuses every watcher\n"
                    "  --spectate-delay seconds the watchers see the fight late (default 0, at most 7), against stream sniping\n"
                    "  --sim-exe   the server's own copy of every world fight: this game executable, started headless per fight as a\n"
                    "              trusted spectator (the first donor of a joiner's state, the desync referee, the kills and deaths);\n"
                    "              --sim-elf the game's ELF (it runs in the ELF's folder, the discroot), --sim-iso the disc image,\n"
                    "              --sim-log a folder for its output (copy-WRLD.log, and the fight before as copy-WRLD.prev.log),\n"
                    "              --sim-env one more variable for it (repeatable; checks give it what they give every member's game)\n"
                    "  --server-clock  with --sim-exe: the world's fights run on the server's frames (sealed at their deadlines with the\n"
                    "              inputs that came, so nobody waits for anybody; each member's delay covers its own path only), when\n"
                    "              every member's build knows it (wire level 6); else that fight plays lockstep\n"
                    "  --rollback-defer  with --server-clock: the frames a member's rollback may wait to correct a prediction wrong only in\n"
                    "              the sticks, the mouse or the camera (MATCH rbk), 1 (default: at once) to 3; a wrong button is corrected at once\n"
                    "  --clock-own-start  with --server-clock: each member starts at its own delay instead of the farthest member's, and its\n"
                    "              delay advice waits for its own first second only, so a far or slow member's start costs the others nothing\n"
                    "  --private-clock  with --server-clock: a private lobby's match runs on the clock too, so one friend's bad link lags only\n"
                    "              that friend; one that falls behind is taken out and its seat plays neutral (no bot takes it). It needs no\n"
                    "              copy (--server-clock alone does)\n"
                    "  --test-step-at <frame>  tests only: a private match on the clock that can drop to 30 Hz does so once its sealed\n"
                    "              frames reach this one, whatever its members' rate\n"
                    "  --no-step-switch  a private match on the clock keeps 60 Hz even when a member's game cannot hold it (the A/B of the\n"
                    "              30 Hz switch)\n"
                    "  --copy-stall-keeps-seats  a copy late with its hashes is only late (judged without it, still drawing) until it catches\n"
                    "              up or 20 s pass; when it leaves, the seats whose game runs (stream-first, demoted) stay and run it\n"
                    "  --copy-restart  when the copy leaves a world fight and another can start (its copy host connected), one starts at\n"
                    "              once from a member's state (twice a fight at most); the thin seats wait 20 s for its drawing\n"
                    "  --state-at-fight  a stream-first joiner's state is asked once its game is at the fight (its first sample), not\n"
                    "              when it joins: the state does not share its line with the stage's load, and is fresher\n"
                    "  --thin-stream  with --sim-exe: a spectator whose device only draws (HELLO thin=1, wire level 7) gets the server's\n"
                    "              copy's drawing of a world fight instead of its inputs, and runs no game during the fight\n"
                    "  --thin-pace  with --thin-stream: a thin client on a WebSocket gets a new frame only while the frames already on their way\n"
                    "              to it are not late (a ping after each frame comes back within 80 ms of its fastest round trip): a slow\n"
                    "              link gets fewer frames, not older ones\n"
                    "  --copy-secret-file  with no --sim-exe: every world fight's copy runs on another machine, on the copy host that\n"
                    "              proves this file's secret (wotm_server --copy-host); with none connected a fight goes on without a copy\n"
                    "              until one connects (then the copy starts from a member's state).\n"
                    "              --thin-stream applies to the fights that have one; --server-clock to every world fight\n"
                    "  --copy-listen  with --copy-secret-file: the copy hosts' own TCP port, on this internal address only (never the public\n"
                    "              lobby port; let the firewall take it from the copy VM alone)\n"
                    "  --copy-wake    with --world and --copy-secret-file: script run detached as `<script> start` when a world player\n"
                    "              presses something while no copy host is connected (at most once a minute; a join or a watch alone never\n"
                    "              wakes it), `<script> stop` --copy-wake-idle minutes (default 15) after the last press, whoever is still in\n"
                    "              the world, and `<script> enforce` every 5 min, whose report of the month's hours raises a \"copy budget\n"
                    "              alert:\" log line at 50%% and at 80%% of the budget (see tools/copy_vm.sh)\n"
                    "  --copy-wake-idle  with --copy-wake: minutes after the last press before running `<script> stop` (default 15, at least 1)\n"
                    "  --turn-secret-file  turn voice chat on: the coturn relay's shared secret (static-auth-secret), read from this file\n"
                    "  --turn-urls      the relay's turn: URLs the pages get, comma-separated (e.g. turn:ws.playwotm.com:3478?transport=udp,\n"
                    "                   turn:ws.playwotm.com:3478?transport=tcp)\n"
                    "  --turn-ttl       seconds a relay credential is good for (default 600)\n"
                    "  --voice-mints-per-address  relay credentials one client address (an IPv6 /64) may mint per --turn-ttl (default 8: four\n"
                    "                   players with their renewals; times coturn's user-quota it must stay well under its total-quota)\n"
                    "              Secrets come from files so they never show in the process list. Voice goes through the relay only,\n"
                    "              never peer to peer\n"
                    "  --master    run the master server instead: the list of servers that announce themselves\n"
                    "  --copy-host run a copy host instead: the server's copy of each world fight runs on this machine (the --sim-* files\n"
                    "              are this machine's); it dials that server (its --copy-listen address and port), proves the\n"
                    "              --copy-secret-file secret, and tries again every 2 s while the server is unreachable\n"
                    "  --copy-host-idle  the copy VM's own watchdog: with no copy run and none asked for in this many minutes it runs\n"
                    "              --copy-host-idle-command once (e.g. 'sudo /sbin/poweroff'), so a stop the server never sent leaves no\n"
                    "              machine billing\n");
        return 2;
    }
}

int main(int argc, char **argv)
{
    wotm_net::ServerConfig cfg;
    bool master = false, portGiven = false, copyWakeIdleGiven = false;
    std::string copyHost, copyListen, copyIdleCommand;   // --copy-host <server>[:port], --copy-listen <IP>[:port], --copy-host-idle-command
    int copyIdleMin = 0;                                  // --copy-host-idle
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
        else if (a == "--bigmap-stages" && hasValue)
            cfg.bigMapStages = argv[++i];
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
        else if (a == "--world-idle" && hasValue)
            cfg.worldIdleMs = std::max(0, std::atoi(argv[++i])) * 60000;
        else if (a == "--world-bots")
            cfg.worldBots = true;
        else if (a == "--world-park-seats")
            cfg.worldParkSeats = true;
        else if (a == "--world-monsters" && hasValue)
            cfg.worldMonsters = wotm_net::Server::worldMonstersFor(std::atoi(argv[++i]));
        else if (a == "--world-bigmap-monsters" && hasValue)
            cfg.worldBigMapMonsters = wotm_net::Server::worldBigMapMonstersFor(argv[++i]);
        else if (a == "--world-bigmap-seats" && hasValue)
            cfg.worldBigMapSeats = wotm_net::Server::worldBigMapSeatsFor(argv[++i]);
        else if (a == "--spectators" && hasValue)
            cfg.spectators = std::max(0, std::atoi(argv[++i]));
        else if (a == "--spectate-delay" && hasValue)
            cfg.spectateDelayMs = std::max(0, std::atoi(argv[++i])) * 1000;
        else if (a == "--sim-exe" && hasValue)
            cfg.simExe = argv[++i];
        else if (a == "--sim-elf" && hasValue)
            cfg.simElf = argv[++i];
        else if (a == "--sim-iso" && hasValue)
            cfg.simIso = argv[++i];
        else if (a == "--sim-log" && hasValue)
            cfg.simLogDir = argv[++i];
        else if (a == "--sim-env" && hasValue && std::strchr(argv[i + 1], '='))
            cfg.simEnv.push_back(argv[++i]);
        else if (a == "--copy-stall-keeps-seats")
            cfg.copyStallKeepsSeats = true;
        else if (a == "--state-at-fight")
            cfg.stateAtFight = true;
        else if (a == "--copy-restart")
            cfg.copyRestart = true;
        else if (a == "--server-clock")
            cfg.serverClock = true;
        else if (a == "--clock-own-start")
            cfg.clockOwnStart = true;
        else if (a == "--private-clock")
            cfg.privateClock = true;
        else if (a == "--rollback-defer" && hasValue)
            cfg.rollbackDefer = std::clamp(std::atoi(argv[++i]), 1, 3);
        else if (a == "--thin-stream")
            cfg.thinStream = true;
        else if (a == "--thin-pace")
            cfg.thinPace = true;
        else if (a == "--test-drop-promote")
            cfg.dropPromote = true;
        else if (a == "--test-step-at" && hasValue)
            cfg.testStepAt = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
        else if (a == "--no-step-switch")
            cfg.stepSwitch = false;
        else if (a == "--turn-secret-file" && hasValue)
        {
            if (!readSecret(argv[++i], cfg.turnSecret))
                return 1;
        }
        else if (a == "--turn-urls" && hasValue)
            cfg.turnUrls = argv[++i];
        else if (a == "--voice-mints-per-address" && hasValue)
            cfg.voiceMintsPerAddress = std::max(1, std::atoi(argv[++i]));
        else if (a == "--turn-ttl" && hasValue)
            cfg.turnTtlS = std::max(60, std::atoi(argv[++i]));
        else if (a == "--master")
            master = true;
        else if (a == "--copy-secret-file" && hasValue)
        {
            if (!readSecret(argv[++i], cfg.copySecret))
                return 1;
        }
        else if (a == "--copy-host" && hasValue)
            copyHost = argv[++i];
        else if (a == "--copy-listen" && hasValue)
            copyListen = argv[++i];
        else if (a == "--copy-wake" && hasValue)
            cfg.copyWake = argv[++i];
        else if (a == "--copy-wake-idle" && hasValue)
        {
            cfg.copyIdleSleepMs = std::max(1, std::atoi(argv[++i])) * 60000;
            copyWakeIdleGiven = true;
        }
        else if (a == "--copy-host-idle" && hasValue)
            copyIdleMin = std::max(0, std::atoi(argv[++i]));
        else if (a == "--copy-host-idle-command" && hasValue)
            copyIdleCommand = argv[++i];
        else
            return usage();
    }
    if (!cfg.copySecret.empty() && cfg.copySecret.size() < 16)
    {
        std::fprintf(stderr, "wotm_server: the --copy-secret-file secret is too short (16 characters at least; e.g. openssl rand -hex 32)\n");
        return 1;
    }
    if (!copyHost.empty() && (cfg.copySecret.empty() || cfg.simExe.empty()))
    {
        std::fprintf(stderr, "wotm_server: --copy-host needs --copy-secret-file and --sim-exe\n");
        return usage();
    }
    if (copyHost.empty() && cfg.copySecret.empty() != copyListen.empty())
    {
        std::fprintf(stderr, "wotm_server: --copy-secret-file and --copy-listen go together on the server\n");
        return usage();
    }
    cfg.copyPort = copyListen.empty() ? 0 : kCopyPort;
    if (!copyListen.empty() && !hostPort(copyListen, cfg.copyBind, cfg.copyPort))
    {
        std::fprintf(stderr, "wotm_server: --copy-listen takes <IP>[:<port 1-65535>]: %s\n", copyListen.c_str());
        return usage();
    }
    if ((copyIdleMin > 0) != !copyIdleCommand.empty())
    {
        std::fprintf(stderr, "wotm_server: --copy-host-idle and --copy-host-idle-command go together\n");
        return usage();
    }
    if (copyHost.empty() && !cfg.simExe.empty() && !cfg.copySecret.empty())
    {
        std::fprintf(stderr, "wotm_server: the copy runs here (--sim-exe) or on a copy host (--copy-secret-file), not both\n");
        return usage();
    }
    if (copyWakeIdleGiven && cfg.copyWake.empty())
    {
        std::fprintf(stderr, "wotm_server: --copy-wake-idle needs --copy-wake\n");
        return usage();
    }
    if (!cfg.copyWake.empty() && (!copyHost.empty() || !cfg.simExe.empty() || cfg.copySecret.empty() || !cfg.world))
    {
        std::fprintf(stderr, "wotm_server: --copy-wake needs --world and --copy-secret-file (not --sim-exe or --copy-host)\n");
        return usage();
    }
    if (const std::string err = wotm_net::Server::clockArgsError(cfg); !err.empty())
    {
        std::fprintf(stderr, "wotm_server: %s\n", err.c_str());
        return usage();
    }
    if (cfg.thinPace && !cfg.thinStream)
    {
        std::fprintf(stderr, "wotm_server: --thin-pace needs --thin-stream\n");
        return usage();
    }
    if (cfg.thinStream && cfg.simExe.empty() && cfg.copySecret.empty())
    {
        std::fprintf(stderr, "wotm_server: --thin-stream needs --sim-exe or --copy-secret-file (the server's copy of the fight)\n");
        return usage();
    }
    if (!cfg.simExe.empty() && (cfg.simElf.empty() || cfg.simIso.empty()))
    {
        std::fprintf(stderr, "wotm_server: --sim-exe needs --sim-elf and --sim-iso\n");
        return usage();
    }
    // a watcher mid-fight starts from a kept state at least the delay old, and a kept state lives at most half the watcher lag limit
    if (cfg.spectateDelayMs > 0 && cfg.spectateDelayMs >= std::min(cfg.stateCacheMs, cfg.watchBehindMs / 2))
    {
        std::fprintf(stderr, "wotm_server: --spectate-delay must be under %d s (half the %d s a watcher may fall behind)\n",
                     std::min(cfg.stateCacheMs, cfg.watchBehindMs / 2) / 1000, cfg.watchBehindMs / 1000);
        return 2;
    }
    if (cfg.turnSecret.empty() != cfg.turnUrls.empty())
    {
        std::fprintf(stderr, "wotm_server: voice needs both --turn-secret-file and --turn-urls\n");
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
    if (!copyHost.empty())
    {
        wotm_net::CopyHostConfig hc;
        hc.port = kCopyPort;
        if (!hostPort(copyHost, hc.server, hc.port))
        {
            std::fprintf(stderr, "wotm_server: --copy-host takes <server>[:<port 1-65535>]: %s\n", copyHost.c_str());
            return usage();
        }
        hc.idleStopMs = copyIdleMin * 60000;
        hc.secret = cfg.copySecret;
        hc.exe = cfg.simExe, hc.elf = cfg.simElf, hc.iso = cfg.simIso, hc.logDir = cfg.simLogDir;
        wotm_net::CopyHost host(hc);
        std::printf("[copy host] runs the copies of %s:%u's world fights: %s (its ELF %s, disc %s)\n", hc.server.c_str(), hc.port,
                    hc.exe.c_str(), hc.elf.c_str(), hc.iso.c_str());
        bool idleRan = false;   // the idle command runs once per idle spell
        while (!g_stop)
        {
            host.poll(50);
            if (host.idleTooLong() && !idleRan)
            {
                std::printf("[copy host] no copy for %d min: %s\n", copyIdleMin, copyIdleCommand.c_str());
                std::fflush(stdout);
                wotm_net::ChildProcess::Spec spec;
                spec.program = "/bin/sh";
                spec.args = {"-c", copyIdleCommand};
                spec.env = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin"};
                std::string err;
                wotm_net::ChildProcess idle;
                if (!idle.start(spec, err))
                    std::printf("[copy host] the idle command did not start: %s\n", err.c_str());
                else
                    while (idle.running())
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            idleRan = host.idleTooLong();
        }
        std::printf("[copy host] shut down\n");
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
