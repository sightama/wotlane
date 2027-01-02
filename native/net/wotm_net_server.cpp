// ABOUTME: Netcode server implementation: lobby (text lines over TCP or WebSocket) and lockstep matches over ENet or WebSocket
// ABOUTME: (input relay, delay from ping, state hashes, drops). No game code; runs in wotm_server and in the tests.
#include "wotm_net_server.hpp"
#include "wotm_net_judging.hpp"
#include "wotm_net_quorum.hpp"
#include "wotm_confighash.hpp"
#include "wotm_modifiers.hpp"
#include "wotm_monsters.hpp"

#include <enet/enet.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <set>
#include <tuple>
#include <utility>
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#ifdef __APPLE__
#include <crt_externs.h>
#else
extern char **environ;
#endif
#endif

namespace wotm_net
{
    namespace fs = std::filesystem;

    namespace
    {
        const char *const kBadPick = "ERROR bad monster (a monster number, or <monster>:<skin id> with a-z, 0-9 and _ in the skin id, "
                                     "not starting with a digit)";
        // a game that would run a fight past 16 monsters (Match::past16) cannot hold them: only one that draws the copy's stream joins
        const char *const kPast16Refusal = "ERROR past16 this fight has more monsters than a game that runs it can hold; join it as a thin "
                                           "player, or join the next fight";
        // #124: once a match dropped to 30 Hz, a client below the switch's level cannot follow it (it never gets the Step)
        const char *const kStepSwitchRefusal = "ERROR step-switch this match dropped to 30 Hz (a player's device could not hold 60) and this "
                                               "version cannot follow it: reload the page for the current wotlane";
        // a client that draws and knows past16, when no copy draws the fight (it did not start, or it went)
        const char *const kPast16NoDrawingRefusal = "ERROR past16 the server is not drawing this fight right now; join the next fight";
        const char *const kPast16WatchRefusal = "ERROR watch-unsupported this fight has more monsters than a game that runs it can hold; "
                                                "watch it as a thin spectator";
        // a thin spectator that knows past16, when no copy draws the fight
        const char *const kPast16NoDrawingWatchRefusal = "ERROR watch-unsupported the server is not drawing this fight right now; watch the "
                                                         "next one";
        // a client below the fight's wire level (Server::past16Wire): a reload gets its page the level, drawing alone would not
        const char *const kPast16WireRefusal = "ERROR past16 this fight needs a newer page; reload the page to join it, or join the next fight";
        const char *const kPast16WireWatchRefusal = "ERROR watch-unsupported this fight needs a newer page; reload the page to watch it";

        // peer->data holds the match's (lobby, slot): 1 + lobby * kTagStride + slot (0 = no token yet). A slot is a seat (below
        // Server::kWatcherTag) or a watcher's entry (kWatcherTag + its index): a lobby has room for kTagStride - kWatcherTag watchers
        constexpr int kTagStride = 256;
        void *peerTag(int lobby, int slot) { return reinterpret_cast<void *>(static_cast<uintptr_t>(1 + lobby * kTagStride + slot)); }


        std::string join(const std::vector<std::string> &v, const char *sep)
        {
            std::string s;
            for (size_t i = 0; i < v.size(); ++i)
                s += (i ? sep : "") + v[i];
            return s;
        }
    }

    namespace
    {
        diag::Limits diagLimits(const ServerConfig &c)
        {
            diag::Limits l;
            l.keepDays = c.diagKeepDays;
            l.maxTotalBytes = c.diagMaxTotalBytes;
            l.maxFileBytes = c.diagMaxFileBytes;
            return l;
        }

        bool validLobbyCode(const std::string &code)
        {
            return code.size() == 4u && code.find_first_not_of(proto::kCodeLetters) == std::string::npos;
        }

        constexpr int kStickRest = 0x20;   // how far a stick may sit from its center (0x80) and still be at rest

        // a pad state someone made: a button down, a stick out of its rest (a worn stick drifts a little), or the mouse moved. The
        // neutral pad an idle tab sends is not
        bool realInput(const PadState &s)
        {
            const auto out = [](uint8_t axis) { return std::abs(static_cast<int>(axis) - 0x80) > kStickRest; };
            return s.buttons != PadState{}.buttons || out(s.lx) || out(s.ly) || out(s.rx) || out(s.ry) || s.mouseX != 0 || s.mouseY != 0;
        }

        constexpr std::chrono::minutes kWorldNameForget{2};   // a name out of the world this long starts over when it comes back

        // the value of `key=` among the words of `text` ("" if none)
        std::string wordValue(const std::string &text, const std::string &key)
        {
            for (size_t at = text.find(key + "="); at != std::string::npos; at = text.find(key + "=", at + 1))
                if (at == 0 || text[at - 1] == ' ' || text[at - 1] == '\n')
                {
                    const size_t from = at + key.size() + 1;
                    return text.substr(from, text.find_first_of(" \n", from) - from);
                }
            return {};
        }
    }

    Server::Server(ServerConfig c) : cfg_(c), archive_(c.diagDir, diagLimits(c)), rng_(std::random_device{}())
    {
        archive_.onWrite(c.onDiagWrite);
        lobbies_.resize(static_cast<size_t>(std::max(1, c.lobbies)));
        // a fight's watchers and the server's copy must fit in a peer's tag
        cfg_.spectators = std::min(cfg_.spectators, kTagStride - kWatcherTag - 1);
        // the copy runs in its ELF's folder: the files it is given are named from the server's folder
        for (std::string *path : {&cfg_.simElf, &cfg_.simIso, &cfg_.simLogDir})
            if (!path->empty())
                *path = fs::absolute(*path).string();
    }

    Server::~Server()
    {
        {
            std::lock_guard<std::mutex> lk(announceMu_);
            stopAnnouncing_ = true;
        }
        announceCv_.notify_all();
        if (announcer_.joinable())
            announcer_.join();
        log("visitors (shutdown) %s", visitors_.summary().c_str());
        if (host_)
            enet_host_destroy(host_);
        if (enetUp_)
            enet_deinitialize();
    }

    void Server::log(const char *fmt, ...)
    {
        if (!cfg_.log && !cfg_.logSink)
            return;
        va_list ap;
        va_start(ap, fmt);
        va_list again;
        va_copy(again, ap);
        const int n = std::vsnprintf(nullptr, 0, fmt, ap);
        std::string line = "[server] ";
        if (n > 0)
        {
            std::vector<char> text(static_cast<size_t>(n) + 1u);
            std::vsnprintf(text.data(), text.size(), fmt, again);
            line += text.data();
        }
        va_end(again);
        va_end(ap);
        if (cfg_.log)
        {
            std::printf("%s\n", line.c_str());
            std::fflush(stdout);
        }
        if (cfg_.logSink)
            cfg_.logSink(line);
    }

    bool Server::start(std::string &err)
    {
        cfg_.maxPlayers = std::clamp(cfg_.maxPlayers, 1, proto::kMaxPlayers);
        // seats past 8 are pad AIs of a big fight: the world's fights only, on a build that has them (an older one refuses the MATCH)
        if (cfg_.maxPlayers > kMaxLobbyPlayers && !cfg_.world)
        {
            err = "--players past " + std::to_string(kMaxLobbyPlayers) + " is for the global world (--world); lobbies hold 8";
            return false;
        }
        if (cfg_.maxPlayers > kMaxLobbyPlayers && cfg_.worldBuild.empty())
        {
            err = "--players past " + std::to_string(kMaxLobbyPlayers) +
                  " needs --world-build (the simulation id of a build with 16 controllers and the big-fight tables)";
            return false;
        }
        if (!listener_.listen(cfg_.port))
        {
            err = "could not listen on TCP port " + std::to_string(cfg_.port);
            return false;
        }
        if (enet_initialize() != 0)
        {
            err = "enet_initialize failed";
            return false;
        }
        enetUp_ = true;
        ENetAddress a;
        a.host = ENET_HOST_ANY;
        a.port = cfg_.port;
        // a peer for every seat, watcher and server's copy each lobby can have (native ones reach the match over UDP), and some spare
        const int peers = std::min(cfg_.lobbies * (cfg_.maxPlayers + cfg_.spectators + 1) + 16, static_cast<int>(ENET_PROTOCOL_MAXIMUM_PEER_ID));
        host_ = enet_host_create(&a, static_cast<size_t>(peers), proto::kChannels, 0, 0);
        if (!host_)
        {
            err = "could not listen on UDP port " + std::to_string(cfg_.port);
            return false;
        }
        log("listening on port %u (TCP lobby, UDP match), up to %d lobbies of up to %d players", cfg_.port, cfg_.lobbies, cfg_.maxPlayers);
        if (cfg_.wsPort)
        {
            if (!wsListener_.listen(cfg_.wsPort, cfg_.wsBind.c_str()))
            {
                err = "could not listen for WebSocket on " + cfg_.wsBind + ":" + std::to_string(cfg_.wsPort);
                return false;
            }
            log("WebSocket (browser) lobby and match on %s:%u (/lobby, /match)", cfg_.wsBind.c_str(), cfg_.wsPort);
        }
        if (cfg_.copyPort)
        {
            if (cfg_.copySecret.empty() || cfg_.copyBind.empty() || !copyListener_.listen(cfg_.copyPort, cfg_.copyBind.c_str()))
            {
                err = "could not listen for copy hosts on " + cfg_.copyBind + ":" + std::to_string(cfg_.copyPort) + " (it needs the secret too)";
                return false;
            }
            log("copy hosts on %s:%u", cfg_.copyBind.c_str(), cfg_.copyPort);
        }
        if (archive_.enabled())
        {
            archive_.prune();
            lastPrune_ = Clock::now();
            log("diagnostics: one file per match in %s (kept %d days, at most %llu MB in all)", cfg_.diagDir.c_str(), cfg_.diagKeepDays,
                static_cast<unsigned long long>(cfg_.diagMaxTotalBytes >> 20));
        }
        if (!cfg_.announceHost.empty())
        {
            log("announcing as %s to the master %s:%u every %d s", cfg_.name.c_str(), cfg_.announceHost.c_str(), cfg_.announcePort,
                cfg_.announceEveryMs / 1000);
            announcer_ = std::thread([this] { announceLoop(); });
        }
        if (!wotm::worldstages::parseBigMapList(cfg_.bigMapStages, bigMapList_))
        {
            err = "--bigmap-stages \"" + cfg_.bigMapStages + "\": stock stage numbers, none twice, like 4,9";
            return false;
        }
        // --world-bigmap-monsters runs only where its fights can be: a world with big-map cities, the server clock and the thin stream
        if (worldBigMapMonstersFor(std::to_string(cfg_.worldBigMapMonsters)) < 0)   // the flag's range, also for a count set directly
        {
            err = "--world-bigmap-monsters takes 0 (off) or 17 to 30";
            return false;
        }
        if (cfg_.worldBigMapMonsters > 0)
            for (const auto &[off, need] : {std::pair{!cfg_.world, "--world"}, std::pair{bigMapList_.empty(), "--bigmap-stages"},
                                            std::pair{!cfg_.serverClock, "--server-clock"}, std::pair{!cfg_.thinStream, "--thin-stream"}})
                if (off)
                {
                    err = std::string("--world-bigmap-monsters needs ") + need + " (its fights are big-map world fights its copy draws)";
                    return false;
                }
        // --world-bigmap-seats seats such a fight's AIs: as many as there are, at most
        if (worldBigMapSeatsFor(std::to_string(cfg_.worldBigMapSeats)) < 0)
        {
            err = "--world-bigmap-seats takes 0 (off) or 17 to " + std::to_string(proto::kMaxSeats);
            return false;
        }
        if (cfg_.worldBigMapSeats > 0 && cfg_.worldBigMapMonsters < cfg_.worldBigMapSeats)
        {
            err = "--world-bigmap-seats needs --world-bigmap-monsters of at least as many (the seats past the world's are its AIs)";
            return false;
        }
        if (cfg_.world)
        {
            if (!wotm::worldstages::parseList(cfg_.worldStages, worldList_))
            {
                err = "--world-stages \"" + cfg_.worldStages + "\": a list of at least two different stock stage numbers, like 1,4,9";
                return false;
            }
            // a build without the big-fight tables refuses a list past 8 monsters: the first player's build can't decide it
            if (cfg_.worldMonsters > 8 && cfg_.worldBuild.empty())
            {
                err = "--world-monsters past 8 needs --world-build (the simulation id of a build with the big-fight tables)";
                return false;
            }
            if (cfg_.worldBigMapMonsters > 0 && cfg_.worldBuild.empty())
            {
                err = "--world-bigmap-monsters needs --world-build (the simulation id of a build with the past-16 tables)";
                return false;
            }
            openWorld();
        }
        return true;
    }

    void Server::openWorld()
    {
        Lobby &l = lobbies_.front();
        l.open = true;
        l.world = true;
        l.code = proto::kWorldCode;
        l.name = "World";
        l.stage = wotm::worldstages::indexOf(worldList_, "9") >= 0 ? "9" : worldList_.front();
        resetWorld(l);
        log("the global world is open: lobby %s, stage %s, mods \"%s\"", l.code.c_str(), l.stage.c_str(), l.mods.c_str());
        if (cfg_.worldRotateMs > 0)
            log("the world rotates every %d s through %s, the vote open for the last %d s", cfg_.worldRotateMs / 1000, cfg_.worldStages.c_str(),
                std::min(cfg_.worldVoteMs, cfg_.worldRotateMs) / 1000);
        if (cfg_.worldBuild.empty())
            log("warning: no --world-build: the first player to join sets the build everyone else must match");
        if (const int n = worldFightMonsters(cfg_.maxPlayers, cfg_.worldMonsters); n > cfg_.maxPlayers)
            log("a world fight has %d monsters: %d seats and %d of the game's own AIs (--world-monsters %d)", n, cfg_.maxPlayers,
                n - cfg_.maxPlayers, cfg_.worldMonsters);
        if (!cfg_.simExe.empty())
            log("every world fight gets the server's own copy: %s (its ELF %s, disc %s)", cfg_.simExe.c_str(), cfg_.simElf.c_str(), cfg_.simIso.c_str());
        else if (!cfg_.copySecret.empty())
            log("every world fight gets the server's copy on a copy host while one is connected (wotm_server --copy-host)");
        if (!cfg_.copyWake.empty())
        {
            // a restart forgets any timer it had: arm the idle stop timer from startup until someone joins or it fires once
            copyMayBeRunning_ = true;
            copyIdleArmed_ = true;
            copyIdleSince_ = Clock::now();
            copyBudgetCheckedAt_ = copyIdleSince_;
            log("copy wake: %s (cooldown %d s, sleep %d s after the last press)", cfg_.copyWake.c_str(), cfg_.copyWakeCooldownMs / 1000,
                cfg_.copyIdleSleepMs / 1000);
        }
    }

    // nobody left in the world: it takes the next build; the next match is on the stage the rotation reached
    void Server::resetWorld(Lobby &l)
    {
        int mods = 0;
        wotm::modifiers::parse(cfg_.worldMods, mods);
        l.wins = 0;
        l.mods = wotm::modifiers::format(mods);
        l.build = cfg_.worldBuild;
        l.host = -1;
        l.password.clear();
        l.members.clear();
        l.ghosts.clear();
        l.bans.clear();
        l.worldCounting = false;
        l.worldStarter = -1;
        l.worldBotsOff = !cfg_.worldBots;
        l.worldRestarted = false;
        l.worldLastRestart = {};
        l.worldRestartGraceUntil = {};
        l.worldReturning.clear();
        l.worldQueuedJoiners.clear();
        l.worldSavedVotes.clear();
        l.worldEndsAt = {};
        l.worldVote.clear();
        l.worldRotating = false;
    }

    void Server::poll(int ms)
    {
        if (!host_)   // start failed or was never called
            return;
        // the wait is for any socket, not only ENet's: a browser's pong or input is read as it arrives, not after the poll's wait
        std::vector<SocketHandle> sockets{host_->socket, listener_.handle(), wsListener_.handle(), copyListener_.handle()};
        for (const std::unique_ptr<Conn> &c : conns_)
            if (c)
                sockets.push_back(c->link->handle());
        for (const std::unique_ptr<WsLink> &l : wsPending_)
            sockets.push_back(l->handle());
        for (const std::unique_ptr<WsPeer> &p : wsPeers_)
            sockets.push_back(p->link->handle());
        for (const ClosingWs &c : wsClosing_)
            sockets.push_back(c.link->handle());
        for (const ClosingTcp &c : tcpClosing_)
            sockets.push_back(c.link->handle());
        waitAnyReadable(sockets, ms);
        // the pass after the wait is timed part by part: one over diag::PassTimer::kSlow holds every match and lobby, and gets a line
        pass_.start(Clock::now(), archive_.busy());
        const auto lap = [this](const char *part) { pass_.lap(part, Clock::now(), archive_.busy()); };
        drainClosingTcp();
        lap("drainClosingTcp");
        acceptAndReadLobby();
        lap("acceptAndReadLobby");
        serviceWebSockets();
        lap("serviceWebSockets");
        serviceEnet(0);
        lap("serviceEnet");
        tickMatches();
        lap("tickMatches");
        tickCopies();
        lap("tickCopies");
        tickCopyWake();
        lap("tickCopyWake");
        tickWorld();
        lap("tickWorld");
        tickWorldRotation();
        lap("tickWorldRotation");
        tickWorldIdle();
        lap("tickWorldIdle");
        tickLobbyPings();
        lap("tickLobbyPings");
        expireGhosts();
        lap("expireGhosts");
        enet_host_flush(host_);   // what those queued for ENet (the relays) goes out now, not after the next poll's wait
        lap("enet_host_flush");
        updateCounts();
        logVisitors();
        lap("logVisitors");
        if (archive_.enabled() && Clock::now() - lastPrune_ >= std::chrono::hours(1))
        {
            archive_.prune();
            lastPrune_ = Clock::now();
        }
        lap("prune");
        if (const std::string line = pass_.finish(Clock::now()); !line.empty())
            log("%s", line.c_str());
    }

    bool Server::idle() const
    {
        if (host_ && host_->connectedPeers > 0)
            return false;
        if (!wsPending_.empty() || !wsPeers_.empty())
            return false;
        // a copy host alone keeps nothing to tick
        if (std::any_of(conns_.begin(), conns_.end(), [](const std::unique_ptr<Conn> &c) { return c != nullptr && !c->copyHost; }))
            return false;
        return std::none_of(lobbies_.begin(), lobbies_.end(), [](const Lobby &l) { return l.match != nullptr; });
    }

    // ---- public listing (master server) ----

    void Server::updateCounts()
    {
        int open = 0, waiting = 0, players = 0;
        for (const Lobby &l : lobbies_)
        {
            if (!l.open)
                continue;
            ++open;
            waiting += l.match ? 0 : 1;
            players += static_cast<int>(l.match ? l.match->slots.size() : l.members.size());
        }
        open_ = open, waiting_ = waiting, players_ = players;
    }

    // On its own thread, so a slow or unreachable master never holds up the lobby or a match. A failed announce is retried at the
    // next interval (the master keeps a server listed for 3 intervals).
    void Server::announceLoop()
    {
        const std::string name = proto::cleanName(cfg_.name).empty() ? "wotlane" : proto::cleanName(cfg_.name);
        bool warned = false;
        std::unique_lock<std::mutex> lk(announceMu_);
        while (!stopAnnouncing_)
        {
            lk.unlock();
            LineSocket s;
            std::string reply;
            const bool ok = s.connect(cfg_.announceHost, cfg_.announcePort, 2000) &&
                            s.sendLine("ANNOUNCE " + std::to_string(proto::kProtocol) + " " + std::to_string(cfg_.port) + " " +
                                       std::to_string(open_.load()) + " " + std::to_string(waiting_.load()) + " " +
                                       std::to_string(players_.load()) + " " + std::to_string(cfg_.lobbies) + " " + name) &&
                            s.readLine(reply, 2000) && reply == "OK";
            if (ok == warned)   // log the first failure and the recovery, not every attempt
            {
                warned = !ok;
                log(ok ? "master %s:%u reachable again" : "could not announce to the master %s:%u (%s)", cfg_.announceHost.c_str(),
                    cfg_.announcePort, ok ? "" : (reply.empty() ? "no answer" : reply.c_str()));
            }
            lk.lock();
            announceCv_.wait_for(lk, std::chrono::milliseconds(cfg_.announceEveryMs), [this] { return stopAnnouncing_; });
        }
    }

    // ---- lobby ----

    void Server::acceptAndReadLobby()
    {
        LineSocket s;
        std::string peerIp;
        while (listener_.accept(s, &peerIp))
        {
            const std::string address = proto::clientAddress(peerIp, "");
            if (connections() >= static_cast<size_t>(cfg_.maxConnections) ||
                connectionsFrom(address) >= static_cast<size_t>(cfg_.maxConnectionsPerAddress))
            {
                s.sendLine(kServerBusy);
                retireTcp(std::move(s), Clock::now());   // not a hard close: the client may have sent its HELLO already
                continue;
            }
            addConn(std::make_unique<LineSocket>(std::move(s)), false, address);
        }
        while (copyListener_.accept(s, &peerIp))   // its own cap: no lobby crowd keeps the copy host out
        {
            if (std::count_if(conns_.begin(), conns_.end(), [](const auto &c) { return c && c->onCopyPort; }) >= cfg_.copyMaxConnections)
            {
                s.sendLine("ERROR copy-host-busy");
                retireTcp(std::move(s), Clock::now());
                continue;
            }
            Conn &c = addConn(std::make_unique<LineSocket>(std::move(s)), false, proto::clientAddress(peerIp, ""));
            c.onCopyPort = true;
            c.acceptedAt = Clock::now();
        }
        for (size_t i = 0; i < conns_.size(); ++i)
        {
            if (!conns_[i])
                continue;
            const bool alive = conns_[i]->link->pump();
            std::string line;
            while (conns_[i] && conns_[i]->link->nextLine(line))
                handleLine(static_cast<int>(i), line);
            if (conns_[i] && (!alive || !conns_[i]->link->open()))
            {
                if (const std::string why = conns_[i]->link->closeWhy(); !why.empty() && !conns_[i]->name.empty())
                    log("%s's lobby connection closed: %s", conns_[i]->name.c_str(), why.c_str());
                if (static_cast<int>(i) == copyHost_)
                    copyHostGone();
                dropMember(static_cast<int>(i));
                conns_[i].reset();
            }
        }
    }

    size_t Server::connections() const
    {
        return static_cast<size_t>(std::count_if(conns_.begin(), conns_.end(), [](const auto &c) { return c != nullptr; })) + wsPeers_.size() +
               wsPending_.size();
    }

    size_t Server::connectionsFrom(const std::string &address) const
    {
        if (address.empty())
            return 0;
        size_t n = 0;
        for (const auto &c : conns_)
            n += c && c->address == address;
        for (const auto &p : wsPeers_)
            n += proto::clientAddress(p->link->peerIp(), p->link->forwardedAddress()) == address;
        return n;
    }

    Server::Conn &Server::addConn(std::unique_ptr<LineLink> link, bool halfRate, std::string address, std::string country)
    {
        auto c = std::make_unique<Conn>();
        c->address = std::move(address);
        c->country = std::move(country);
        c->link = std::move(link);
        c->halfRate = halfRate;
        auto free = std::find(conns_.begin(), conns_.end(), nullptr);
        Conn &added = *c;
        if (free != conns_.end())
            *free = std::move(c);
        else
            conns_.push_back(std::move(c));
        return added;
    }

    static int64_t utcDay()
    {
        return std::chrono::duration_cast<std::chrono::hours>(std::chrono::system_clock::now().time_since_epoch()).count() / 24;
    }

    void Server::countVisitor(const std::string &address, const std::string &country)
    {
        logVisitors();
        visitors_.record(address, country);
    }

    void Server::logVisitors()
    {
        const std::string finished = visitors_.rollTo(utcDay());
        if (!finished.empty())
            log("visitors (day ended) %s", finished.c_str());
        if (Clock::now() - lastVisitorLog_ >= std::chrono::hours(1))
        {
            lastVisitorLog_ = Clock::now();
            log("visitors %s", visitors_.summary().c_str());
        }
    }

    int Server::openLobbies() const
    {
        int n = 0;
        for (const Lobby &l : lobbies_)
            n += l.open ? 1 : 0;
        return n;
    }

    int Server::lobbyByCode(const std::string &code) const
    {
        std::string up = code;
        for (char &ch : up)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        for (size_t i = 0; i < lobbies_.size(); ++i)
            if (lobbies_[i].open && lobbies_[i].code == up)
                return static_cast<int>(i);
        return -1;
    }

    std::string Server::newCode()
    {
        const std::string letters = proto::kCodeLetters;
        for (;;)
        {
            std::string code;
            for (int i = 0; i < 4; ++i)
                code += letters[static_cast<size_t>(rng_() % letters.size())];
            if (lobbyByCode(code) < 0)
                return code;
        }
    }

    std::string Server::lobbyLine(int i) const
    {
        const Lobby &l = lobbies_[static_cast<size_t>(i)];
        std::vector<std::string> names;
        if (l.match)
        {
            for (const Slot &s : l.match->slots)
                if (!(l.world && s.gone))   // a world fight lists its people only: its bot seats are gone from the start and take joiners
                    names.push_back(s.name);
        }
        else
            for (int m : fighters(l))
                names.push_back(conns_[static_cast<size_t>(m)]->name);
        const std::string host = l.host >= 0 && conns_[static_cast<size_t>(l.host)] ? conns_[static_cast<size_t>(l.host)]->name : "-";
        return "LOBBY " + l.code + (l.match ? " playing " : " waiting ") + std::to_string(names.size()) + "/" + std::to_string(seatsOf(l)) +
               (l.password.empty() ? " open " : " locked ") + l.name + " " + host + " " + (names.empty() ? "-" : join(names, ",")) +
               (l.world && l.match && l.match->botsOff ? " bots=0" : "");
    }

    void Server::handleLine(int ci, const std::string &line)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const std::vector<std::string> w = proto::words(line);
        if (w.empty())
            return;
        const std::string &cmd = w[0];
        if (c.copyHost)
            return copyHostLine(ci, line);
        if (c.onCopyPort)   // the copy port: the proof, or nothing
            return copyHostHello(ci, w);
        if (cmd == "COPYHOST" || cmd == "COPYPROOF")   // never on the public lobby port
        {
            c.link->sendLine("ERROR copy-host-off");
            return;
        }
        if (cmd == "HELLO")
        {
            if (w.size() < 3 || w[1] != std::to_string(proto::kProtocol))
            {
                c.link->sendLine("ERROR different protocol (the server speaks " + std::to_string(proto::kProtocol) + "; update wotlane)");
                return;
            }
            c.hello = true;
            c.build = w[2];
            c.halfRate = c.halfRate || proto::keyValues(w)["hz"] == "30";   // HELLO <protocol> <build> [hz=30], or a phone's User-Agent
            c.rejoin = proto::keyValues(w)["rejoin"] == "1";                // [rejoin=1]: TOKEN on join, a ghost when it drops
            c.wire = proto::wireOf(proto::keyValues(w));                    // [wire=<n>]: what this client knows
            c.thin = proto::keyValues(w)["thin"] == "1";                     // [thin=1]: the device only draws (thin spectator)
            c.promote = proto::keyValues(w)["promote"] == "1";               // [promote=1]: runs the game, may join a fight on the stream
            c.demote = proto::keyValues(w)["demote"] == "1";                 // [demote=1]: behind the clock, it switches to the stream
            c.repair = proto::keyValues(w)["repair"] == "1";                 // [repair=1]: its game can load the copy's state mid-fight
            c.ramMb = wotm::worldstages::ramOf(proto::keyValues(w)["ram"]);   // [ram=<MB>]: its game's RAM (big-map stages need 128)
            // [country=<XX>] [path=direct|proxied|fallback]: a page on the direct hostname has no Cloudflare header, so it says its own country
            // (Cloudflare's cdn-cgi/trace) and which path it took; the header wins over the claim
            const WsLink *wsLink = dynamic_cast<WsLink *>(c.link.get());
            if (wsLink && c.country.empty())   // only a browser says a country
                c.country = ws::cleanCountry(proto::keyValues(w)["country"]);
            c.path = wsLink ? proto::resolveVia(proto::keyValues(w)["path"], wsLink->host(), wsLink->country()) : std::string();   // only a browser has a path
            c.link->sendLine("WELCOME " + std::to_string(openLobbies()) + (c.wire >= 1 ? " wire=" + std::to_string(proto::kWire) : ""));
            return;
        }
        if (!c.hello)
        {
            c.link->sendLine("ERROR send HELLO first");
            return;
        }
        if ((cmd == "CHAT" || cmd == "VOTE" || cmd == "MONSTER") && c.lobby >= 0 && lobbies_[static_cast<size_t>(c.lobby)].world)
            noteWorldActive(c.name);   // someone is at the page (worldIdleMs)
        if (cmd == "LIST")
        {
            for (size_t i = 0; i < lobbies_.size(); ++i)
                if (lobbies_[i].open && !(fighters(lobbies_[i]).empty() && !lobbies_[i].ghosts.empty()))   // a lingering lobby isn't open to others
                    c.link->sendLine(lobbyLine(static_cast<int>(i)) +
                                     (c.wire >= proto::kWireWatch ? " watching=" + std::to_string(watcherCount(lobbies_[i])) : "") +
                                     // a page that can play big maps (it said ram=128, which only builds that know big maps send) hears
                                     // that the world's city is one, so it can warm its 128 MB build before it joins
                                     (lobbies_[i].world && wotm::worldstages::isBigMap(bigMapList_, lobbies_[i].stage) &&
                                              bigMapNextFight(c, lobbies_[i], lobbies_[i].stage, false) == wotm::worldstages::BigMapPlay::plays
                                          ? " bigmap=1"
                                          : ""));
            c.link->sendLine("END");
        }
        else if (cmd == "CREATE" && w.size() >= 4)
            createLobby(ci, w);
        else if (cmd == "JOIN" && w.size() >= 4)
            joinLobby(ci, w);
        else if (cmd == "WATCH" && w.size() >= 3)
            watchLobby(ci, w);
        else if (cmd == "REJOIN" && w.size() >= 3)
            rejoinLobby(ci, w);
        else if (cmd == "SET")
            setLobby(ci, w);
        else if (cmd == "CHAT")
            chat(ci, line);
        else if (cmd == "VOICE")
            voiceLine(ci, w);
        else if (cmd == "DIAG")
            diagReport(ci, line);
        else if (cmd == "MONSTER" && w.size() >= 2)
            changeMonster(ci, w);
        else if (cmd == "KICK" && w.size() >= 2)
            kickMember(ci, w[1]);
        else if (cmd == "OWNER" && w.size() >= 2)
            handOver(ci, w[1]);
        else if (cmd == "HEALTH")
            setHealth(ci, w);
        else if (cmd == "VOTE")
            castVote(ci, w);
        else if (cmd == "LEAVE")
        {
            const std::string code = c.lobby >= 0 ? lobbies_[static_cast<size_t>(c.lobby)].code : "";
            leaveLobby(ci);   // the last one out closes the lobby (and the code goes away)
            if (!code.empty())
                c.link->sendLine("LEFT " + code);
        }
        else if (cmd == "START")
        {
            if (c.lobby < 0)
                return void(c.link->sendLine("ERROR join a lobby first"));
            if (lobbies_[static_cast<size_t>(c.lobby)].world)
                return void(c.link->sendLine("ERROR the world starts its own fights"));
            if (lobbies_[static_cast<size_t>(c.lobby)].host != ci)
                return void(c.link->sendLine("ERROR only the lobby owner can start the match"));
            startMatch(c.lobby);
        }
        else
            c.link->sendLine("ERROR unknown command: " + cmd);
    }

    // the monster exists on the disc and still has a free costume given the other members' (costumes as the match hands them out:
    // wotm_monsters::fits). A skin is its own costume: no other member may have the same one, and it takes no disc costume
    bool Server::monsterFits(const Lobby &l, const proto::Pick &pick, std::string &err, int except) const
    {
        const int monster = pick.monster;
        if (wotm_monsters::costumes(monster) == 0)
        {
            err = "invalid monster (no files on the disc)";
            return false;
        }
        if (l.world)   // the world's players must all have the same stock files: no created skins, and up to one per stock costume (4)
        {
            if (!wotm_monsters::playable(monster))
            {
                err = "that monster is not playable in the world";
                return false;
            }
            if (!pick.skin.empty())
            {
                err = "the world has the stock monsters only";
                return false;
            }
            int same = 0;
            for (int m : fighters(l))
                if (m != except && conns_[static_cast<size_t>(m)]->pick.monster == monster)
                    ++same;
            if (same >= wotm_monsters::costumes(monster))
            {
                err = "that monster is full in the world (4 max), pick another";
                return false;
            }
            return true;
        }
        int same = 0;
        for (int m : fighters(l))
            if (m != except && conns_[static_cast<size_t>(m)]->pick.monster == monster)
                ++same;
        if (same >= wotm_monsters::kMaxOfOne)
        {
            err = "that monster is full in the lobby (" + std::to_string(wotm_monsters::kMaxOfOne) + " max), pick another";
            return false;
        }
        if (!pick.skin.empty())
        {
            for (int m : fighters(l))
                if (m != except && conns_[static_cast<size_t>(m)]->pick.monster == monster && conns_[static_cast<size_t>(m)]->pick.skin == pick.skin)
                {
                    err = "that skin is already taken in the lobby (pick another skin or costume)";
                    return false;
                }
            return true;
        }
        int list[wotm_monsters::kMaxList], n = 0;
        for (int m : fighters(l))
            if (m != except && n < wotm_monsters::kMaxList - 1 && conns_[static_cast<size_t>(m)]->pick.skin.empty())
                list[n++] = conns_[static_cast<size_t>(m)]->pick.monster;
        list[n++] = monster;
        if (!wotm_monsters::fits(list, nullptr, n))
        {
            err = "monster has no free costume in the lobby (all its costumes are taken)";
            return false;
        }
        return true;
    }

    // CREATE <lobby> <name> <monster> [password]
    void Server::createLobby(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const std::string lobbyName = proto::cleanName(w[1]), name = proto::cleanName(w[2]);
        proto::Pick pick;
        const std::string password = w.size() >= 5 ? proto::cleanName(w[4]) : "";
        if (lobbyName.empty() || name.empty())
            return void(c.link->sendLine("ERROR empty name (use letters, digits, _ or -)"));
        if (!proto::parsePick(w[3], pick))
            return void(c.link->sendLine(kBadPick));
        int li = -1;
        for (size_t i = 0; i < lobbies_.size() && li < 0; ++i)
            if (!lobbies_[i].open && !lobbies_[i].match)
                li = static_cast<int>(i);
        if (li < 0)
            return void(c.link->sendLine("ERROR the server already has " + std::to_string(lobbies_.size()) + " lobbies open; join one of them"));
        Lobby probe;
        std::string err;
        if (!monsterFits(probe, pick, err))
            return void(c.link->sendLine("ERROR " + err));
        leaveLobby(ci);
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        l.open = true;
        l.code = newCode();
        l.name = lobbyName;
        l.password = password;
        l.host = -1;
        l.stage = "1";
        l.wins = 0;
        l.mods.clear();
        l.members.clear();
        l.build = c.build;
        l.diagFile = archive_.begin(l.code, "lobby");
        c.link->sendLine("CREATED " + l.code);
        log("lobby %s (%s): created by %s%s", l.code.c_str(), l.name.c_str(), name.c_str(), password.empty() ? "" : ", with password");
        addMember(ci, li, name, pick);
    }

    // JOIN <code> <name> <monster> [password]
    void Server::joinLobby(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const int li = lobbyByCode(w[1]);
        const std::string name = proto::cleanName(w[2]);
        proto::Pick pick;
        const std::string password = w.size() >= 5 ? w[4] : "";
        if (!proto::parsePick(w[3], pick))
            return void(c.link->sendLine(kBadPick));
        if (li < 0)
            return void(c.link->sendLine("ERROR no such lobby (check the code)"));
        finishMatchIfEveryoneGone(li);
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (!l.open)
            return void(c.link->sendLine("ERROR no such lobby (check the code)"));
        if (c.lobby == li)
            return void(c.link->sendLine("ERROR you are already in this lobby"));
        if (name.empty())
            return void(c.link->sendLine("ERROR empty name (use letters, digits, _ or -)"));
        if (!l.password.empty() && password != l.password)
            return void(c.link->sendLine("ERROR wrong password (the lobby has a password)"));
        if (fighters(l).empty() && !l.ghosts.empty())   // a lobby waiting for its players' rematch (watchers aside) takes only them, by REJOIN
            return void(c.link->sendLine("ERROR this lobby's players are coming back for a rematch; host or join another one"));
        if (const std::string err = admitError(l, c, name, fighters(l).size() + l.ghosts.size(), pick.monster); !err.empty())
            return void(c.link->sendLine(err));
        for (int m : l.members)
            if (conns_[static_cast<size_t>(m)]->name == name)
                return void(c.link->sendLine("ERROR name already taken in the lobby"));
        for (const Lobby::Ghost &g : l.ghosts)   // a member whose page is reloading keeps its name
            if (g.name == name)
                return void(c.link->sendLine("ERROR name already taken in the lobby"));
        const bool midFightDropIn = l.world && l.match && !l.match->restartsOnJoin();   // a mid-fight drop-in joiner plays the species of the bot whose seat it takes
        const bool restartBotsOff = l.world && l.match && l.match->restartsOnJoin();   // a bots-off fight (not parked) restarts on the same city with the new player
        // a watcher keeps its name, and so does a bots-off fighter whose lobby link went while its game plays on; a seat whose game
        // never connected (its page reloaded first) holds no name, so the reloaded page's JOIN restarts the fight with it
        const auto playsInMatch = [&] {
            for (const Slot &s : l.match->slots)
                if (!s.gone && !s.bot && s.peer && s.name == name)
                    return true;
            return false;
        };
        if (nameInMatch(l, name, true) || (restartBotsOff && playsInMatch()))
            return void(c.link->sendLine("ERROR name already taken in the lobby"));
        std::string err;
        if (!midFightDropIn && !monsterFits(l, pick, err))
            return void(c.link->sendLine("ERROR " + err));
        // the running fight is on the city's big version, which this client can't play: it joins the world without a seat and waits for
        // the next fight (its WORLD lines say wait=bigmap; the rotation sends it LEFT like everyone, and its page joins the next fight)
        if (midFightDropIn && bigMapJoinFight(c, l, false, takeableSeat(*l.match, pick.monster)) != wotm::worldstages::BigMapPlay::plays)
        {
            if (!monsterFits(l, pick, err))   // its pick is the next fight's: checked as any join for one
                return void(c.link->sendLine("ERROR " + err));
            leaveLobby(ci);
            c.watcher = false;
            log("lobby %s: %s can't play the fight on the big map of stage %s: waits for the next fight", l.code.c_str(), name.c_str(),
                l.stage.c_str());
            return addMember(ci, li, name, pick);
        }
        if (midFightDropIn && l.match->clock.stepFrom != kNoFrame && c.wire < proto::kWireStepSwitch)
            return void(c.link->sendLine(kStepSwitchRefusal));
        if (midFightDropIn && l.match->past16)   // only a game that draws the copy's stream and knows past16 takes a seat in such a fight
        {
            const int seat = takeableSeat(*l.match, pick.monster);
            if (c.wire < past16Wire(*l.match))
                return void(c.link->sendLine(kPast16WireRefusal));
            if (seat >= 0 && !thinPlayerFor(*l.match, c, static_cast<size_t>(seat), true, true))   // a client that draws, and no copy draws it
                return void(c.link->sendLine((c.thin || c.promote) && !refereeOf(*l.match) ? kPast16NoDrawingRefusal : kPast16Refusal));
        }
        leaveLobby(ci);
        c.watcher = false;
        if (restartBotsOff)
        {
            if (restartCooldownLeftMs(l, Clock::now()) > 0)
            {
                l.worldQueuedJoiners.push_back(ci);
                addMember(ci, li, name, pick);
                return;
            }
            restartWorldForJoin(li, name);
        }
        addMember(ci, li, name, pick);
        if (midFightDropIn)
            reserveSeat(ci, l, takeableSeat(*l.match, pick.monster));
    }

    // WATCH <code> <name> [password]: the codes after ERROR are what the page tells apart (watch-full, watch-off, watch-unsupported)
    void Server::watchLobby(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const int li = lobbyByCode(w[1]);
        const std::string name = proto::cleanName(w[2]);
        const std::string password = w.size() >= 4 ? w[3] : "";
        if (li < 0)
            return void(c.link->sendLine("ERROR no such lobby (check the code)"));
        finishMatchIfEveryoneGone(li);
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (!l.open || (fighters(l).empty() && !l.ghosts.empty()))
            return void(c.link->sendLine("ERROR no such lobby (check the code)"));
        if (c.lobby == li)
            return void(c.link->sendLine("ERROR you are already in this lobby"));
        if (name.empty())
            return void(c.link->sendLine("ERROR empty name (use letters, digits, _ or -)"));
        if (!l.password.empty() && password != l.password)
            return void(c.link->sendLine("ERROR wrong password (the lobby has a password)"));
        if (const std::string banned = banError(l, c, name); !banned.empty())   // the owner's removals hold for watching too
            return void(c.link->sendLine(banned));
        for (int m : l.members)
            if (conns_[static_cast<size_t>(m)]->name == name)
                return void(c.link->sendLine("ERROR name already taken in the lobby"));
        for (const Lobby::Ghost &g : l.ghosts)
            if (g.name == name)
                return void(c.link->sendLine("ERROR name already taken in the lobby"));
        // a watcher or a fighter still in the match whose lobby connection went: its name stays its own (watcherCount counts by name, and
        // a leaving watcher takes out only the watcher of its name)
        if (nameInMatch(l, name, true) || nameInMatch(l, name, false))
            return void(c.link->sendLine("ERROR name already taken in the lobby"));
        if (!l.watch)
            return void(c.link->sendLine("ERROR watch-off the lobby's owner turned watching off"));
        // a watcher loads the stage too: of the running fight, as it would take it now, or of the next one
        if (const std::string refused = bigMapRefusalFor(c, l, l.stage, l.match ? bigMapJoinFight(c, l, true, -1) : bigMapNextFight(c, l, l.stage, true));
            !refused.empty())
            return void(c.link->sendLine(refused));
        if (!l.build.empty() && l.build != c.build)   // a watcher runs the fight too
            return void(c.link->sendLine("ERROR build differs from the " + std::string(l.world ? "world's" : "lobby's") + " (" + l.build +
                                         "); reload the page for the current wotlane"));
        if (l.match && l.match->clock.stepFrom != kNoFrame && c.wire < proto::kWireStepSwitch)
            return void(c.link->sendLine(kStepSwitchRefusal));
        // a fight in progress is watched from the room's state, which only a drop-in fight (every member at level 4) can send; a thin
        // spectator needs none
        const bool midFight = l.match && l.match->started;
        const bool thin = l.match && thinFor(l, *l.match, c);
        // past 16, what the spectator can act on: a reload for the fight's wire level, drawing, then no copy drawing or no room
        if (l.match && l.match->past16 && c.wire < past16Wire(*l.match))
            return void(c.link->sendLine(kPast16WireWatchRefusal));
        if (l.match && l.match->past16 && !thin)
            return void(c.link->sendLine(!c.thin                ? kPast16WatchRefusal
                                         : !refereeOf(*l.match) ? kPast16NoDrawingWatchRefusal
                                                                : "ERROR watch-full " + std::to_string(cfg_.thinSpectators) +
                                                                      " people are watching this fight already; try again in a minute"));
        if (midFight && !thin && !l.match->dropIn)
            return void(c.link->sendLine("ERROR watch-unsupported this fight can't send its state to a watcher (it has no drop-in); "
                                         "watch the next one from its start"));
        // with a spectate delay the state a donor saves now is live: only a kept state old enough may go to a watcher
        if (midFight && !thin && cfg_.spectateDelayMs > 0 && !stateOldEnough(*l.match))
            return void(c.link->sendLine("ERROR watch-unsupported this fight shows its watchers the past, and has no state old enough yet; "
                                         "watch the next one from its start"));
        if (watcherCount(l) >= cfg_.spectators)
            return void(c.link->sendLine("ERROR watch-full " + std::to_string(cfg_.spectators) + " people are watching already; try again in a minute"));
        leaveLobby(ci);
        c.watcher = true;
        c.pick = {};
        addMember(ci, li, name, c.pick);
        if (l.match)
            addWatcher(l, *l.match, c, midFight);
    }

    bool Server::waitsBigMapFight(const Lobby &l, const Conn &c) const
    {
        // a live seat of its name, or one reserved for it (a joiner's: still the bot's and gone until its takeover); a bot's seat or a
        // departed player's does not, whatever its name
        return l.world && l.match && l.match->bigMap && !l.match->restartsOnJoin() && !c.watcher &&
               std::none_of(l.match->slots.begin(), l.match->slots.end(), [&](const Slot &s) { return holdsPlace(s) && s.name == c.name; });
    }

    // a seat that holds one of the world's places: a live one, or one reserved for a joiner (the bot's, and gone, until its takeover;
    // releaseSeat clears `joiner` when that joiner goes). A seat of 1 to 4 that left after a repair or a promotion made it a joiner again
    // is no bot's, so a stale flag there holds nothing
    bool Server::holdsPlace(const Slot &s) { return !s.gone || (s.joiner && s.bot); }

    int Server::bigMapWaiters(const Lobby &l) const
    {
        return static_cast<int>(std::count_if(l.members.begin(), l.members.end(),
                                              [&](int m) { return waitsBigMapFight(l, *conns_[static_cast<size_t>(m)]); }));
    }

    std::vector<int> Server::fighters(const Lobby &l) const
    {
        std::vector<int> out;
        for (int m : l.members)
            if (!conns_[static_cast<size_t>(m)]->watcher)
                out.push_back(m);
        return out;
    }

    // the watchers in the lobby and the ones still watching its match (one whose lobby connection closed counts once, by name)
    int Server::watcherCount(const Lobby &l) const
    {
        std::set<std::string> names;
        for (int m : l.members)
            if (conns_[static_cast<size_t>(m)]->watcher)
                names.insert(conns_[static_cast<size_t>(m)]->name);
        if (l.match)
            for (const Slot &w : l.match->watchers)
                if (!w.gone && !w.referee && !w.lateCopy)   // the server's own copy is nobody watching
                    names.insert(w.name);
        return static_cast<int>(names.size());
    }

    void Server::addWatcher(Lobby &l, Match &m, Conn &c, bool midFight)
    {
        Slot s;
        s.watcher = true;
        // a device that only draws watches a fight the server's copy records: from any frame, with no state and no inputs
        s.thin = thinFor(l, m, c);
        s.joiner = midFight && !s.thin;
        s.token = newToken();
        s.name = c.name;
        s.reservedAt = Clock::now();
        s.hashFrom = kNoFrame;   // every hash of a watcher is checked against the room's, none joins the quorum
        s.country = c.country, s.via = c.path;
        s.halfRate = c.halfRate;
        s.helloWire = c.wire;
        // a watcher of the fight from its start needs every input from frame 0; one that comes mid-fight needs them from the state's
        // frame, known once it reaches the match (until then it holds no input back)
        s.need.assign(m.slots.size(), midFight || s.thin ? kNoFrame : 0u);
        s.sent = s.need;
        const auto gone = std::find_if(m.watchers.begin(), m.watchers.end(), [](const Slot &w) { return w.gone && !w.peer; });
        const size_t at = static_cast<size_t>(gone - m.watchers.begin());   // a gone watcher's place is reused (its index tags its peer)
        if (gone != m.watchers.end())
            *gone = std::move(s);
        else
            m.watchers.push_back(std::move(s));
        const Slot &added = m.watchers[at];
        // the seat to follow first: the first seat a player holds among those the copy draws and the client knows (the page may pick another)
        size_t follow = 0;
        const int known = c.wire >= proto::kWireWideSeats ? proto::kSceneSeats : proto::kSceneSeatsByte;
        for (size_t i = 0; i < m.slots.size() && i < static_cast<size_t>(known); ++i)
            if (!m.slots[i].gone && !m.slots[i].bot)
            {
                follow = i;
                break;
            }
        m.watchers[at].sceneSeat = static_cast<uint8_t>(follow);   // a thin spectator's frames are that seat's from the first
        c.link->sendLine(matchLine(l, m, follow, added.token) + " watch=1" + (added.thin ? " thin=1" : midFight ? " join=1" : ""));
        log("lobby %s: %s watches the fight%s (%d watching)", l.code.c_str(), c.name.c_str(), midFight ? " in progress" : "", watcherCount(l));
        diagEvent(l, "event=watch_join player=" + c.name + " mid_fight=" + (midFight ? "1" : "0") + " watching=" + std::to_string(watcherCount(l)));
    }

    int Server::takeableSeat(const Match &m, int monster)
    {
        int lowest = -1;
        for (size_t k = firstTakeableSeat(m); k < m.slots.size(); ++k)
        {
            if (!m.slots[k].bot || m.slots[k].joiner)
                continue;
            if (m.monsters[k] == std::to_string(monster))
                return static_cast<int>(k);
            if (lowest < 0)
                lowest = static_cast<int>(k);
        }
        return lowest;
    }

    void Server::reserveSeat(int ci, Lobby &l, int seat)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        Match &m = *l.match;
        Slot &s = m.slots[static_cast<size_t>(seat)];
        s.joiner = true;
        s.stepSeen = false;   // the new holder has said nothing of a switch (#124)
        s.token = newToken();
        s.name = c.name;
        s.reservedAt = Clock::now();
        s.ownFrom = s.hashFrom = kNoFrame;
        s.country = c.country, s.via = c.path, s.viaWebSocket = false;
        s.stats = {};
        s.endedAt = s.seatedAt = {};
        s.halfRate = c.halfRate;
        s.thin = thinPlayerFor(m, c, static_cast<size_t>(seat), true, m.bigMap), s.sceneSeat = static_cast<uint8_t>(seat);   // a thin player takes the seat with no state
        s.promote = s.thin && !c.thin && !m.bigMap;   // a stream-first joiner: thin until its game holds the sealed frames (onPromote); on a big map, for good
        s.sceneHeld = s.thin;
        s.asksAtFight = false, s.stateFloor = 0;
        s.streamable = c.demote && c.wire >= proto::kWireStreamFirst;
        s.helloWire = c.wire;
        s.repairable = c.repair;
        s.rtt = {}, s.budget = 0;   // the new holder's figures are its own
        s.rttGate = {}, s.pongsSeen = 0;
        s.noDonor = false;
        if (s.away)
            setAway(m, seat, false);
        if (m.clock.on && m.started)   // before the start every seat's clock figures are made fresh then
            m.clock.resetSeat(static_cast<size_t>(seat));
        proto::parsePick(m.monsters[static_cast<size_t>(seat)], c.pick);
        sendMembers(c.lobby);
        c.link->sendLine(matchLine(l, m, static_cast<size_t>(seat), s.token) + " join=1" + (s.thin ? " thin=1" : "") + (s.promote ? " promote=1" : ""));
        log("lobby %s: %s joins the fight in seat %d (a bot's, monster %s)", l.code.c_str(), c.name.c_str(), seat + 1,
            m.monsters[static_cast<size_t>(seat)].c_str());
        diagEvent(l, "event=drop_in_reserved player=" + c.name + " seat=" + std::to_string(seat));
    }

    void Server::releaseSeat(Match &m, Slot &s)
    {
        const size_t k = static_cast<size_t>(&s - m.slots.data());
        s.joiner = false;
        s.joined = false;
        s.thin = s.promote = s.streamable = s.repairable = s.repairing = s.sceneHeld = false;
        s.promotedFrom = 0;
        s.asksAtFight = false, s.stateFloor = 0;
        s.demotedAt = s.promoteStateAt = s.repairedAt = s.loadBy = {};
        s.promoteStateRetries = 0;
        s.checkFrom = s.repairFrame = 0;
        s.scenePack.reset(), s.packSeat = 0xFF, s.sceneOut.clear(), s.scenePart = 0, s.sceneFrame = kNoFrame;   // its next holder's frames start alone
        s.ownFrom = s.stateSent = s.hashFrom = s.lastHash = 0;
        s.hasState = false;
        s.joinerHashes.clear();
        s.hashesMatched = 0;
        s.matchedThrough = 0;
        s.checked = false;
        s.token.clear();
        s.name = "CPU" + std::to_string(k + 1);
    }

    void Server::onReady(Match &m, int si, uint32_t frame)
    {
        Slot &s = m.slots[static_cast<size_t>(si)];
        if (!s.joiner || !s.bot || (!s.hasState && !s.thin) || s.gone)
            return;
        // the room's pace is its first incomplete frame: a member with rollback sends inputs past it by its window and delay, so the
        // newest input any member sent is not where a joiner pacing with the room can be
        const uint32_t room = m.inputs.firstMissing();
        uint32_t newest = 0, budget = 0;
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (!m.slots[i].gone || m.slots[i].bot)
            {
                newest = std::max(newest, m.inputs.nextMissing(static_cast<int>(i)));
                budget = std::max(budget, m.slots[i].budget);
            }
        // (a thin player has no state to check: it is seated once it says it is ready)
        if (!s.thin && (room - std::min(room, frame) > kReadyLag || !s.checked || room - std::min(room, s.matchedThrough) > kReadyCheckedLag))
        {
            // why it is not seated yet, once every 5 s (a joiner says ready again every 15 frames)
            const Clock::time_point now = Clock::now();
            if (now - s.readyHeldLoggedAt >= std::chrono::seconds(5))
            {
                s.readyHeldLoggedAt = now;
                log("lobby %s: %s ready at frame %u not seated yet: the room's first incomplete frame is %u (newest input %u, largest rollback budget %u, "
                    "its delay %u), its state %s",
                    lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), s.name.c_str(), frame, room, newest, budget, s.advised,
                    s.checked ? ("matched through frame " + std::to_string(s.matchedThrough)).c_str() : "unchecked");
            }
            return;
        }
        const uint32_t t = newest + s.advised + 2u;
        if (m.clock.on)   // the seal gives the seat bot inputs until t (sealFrame); its proposals start there
            m.clock.proposals[static_cast<size_t>(si)].startAt(t);
        else
            for (uint32_t f = m.inputs.nextMissing(si); f < t; ++f)
                m.inputs.set(si, f, PadState::botInput());
        s.bot = false;
        s.seatedAt = Clock::now();
        s.ownFrom = t;
        if (m.clock.on)   // it comes into a fight already running: its grace counts from here (tickClock)
            m.clock.ranSince[static_cast<size_t>(si)] = s.seatedAt;
        if (s.thin)   // no hashes to check it with: a member at once, outside the quorum
            s.joiner = false;
        for (Slot &o : m.slots)
            o.dirty = true;
        send(s.peer, proto::kControl, proto::encode(proto::Takeover{t}), true);
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - s.reservedAt).count());
        log("lobby %s: %s takes seat %d over from frame %u (%ld ms after joining; ready at %u, the room's first incomplete frame %u, newest input %u)",
            l.code.c_str(), s.name.c_str(), si + 1, t, ms, frame, room, newest);
        diagEvent(l, "event=drop_in_takeover player=" + s.name + " seat=" + std::to_string(si) + " frame=" + std::to_string(t) +
                         " ms=" + std::to_string(ms));
    }

    void Server::onPromote(Match &m, int si, uint32_t frame)
    {
        if (cfg_.dropPromote)
            return;
        Slot &s = m.slots[static_cast<size_t>(si)];
        if (frame == kNoFrame)
        {
            // Demoted seat retrying promotion after a pause on the stream: ask the copy for a fresh state instead of resuming 30 s+ behind.
            // Only demoted seats (demotedAt set) may ask, at most once per promoteStateCooldownMs (~25 s) and kMaxPromoteStateRetries times
            // per demotion; shares any active incomplete transfer so a retry never restarts other waiters' downloads.
            const Clock::time_point now = Clock::now();
            if (!s.promote || !s.thin || s.bot || s.gone || !refereeOf(m) || s.demotedAt == Clock::time_point{} || !s.hasState ||
                s.promoteStateRetries >= kMaxPromoteStateRetries ||
                (s.promoteStateAt != Clock::time_point{} && now - s.promoteStateAt < std::chrono::milliseconds(cfg_.promoteStateCooldownMs)))
                return;
            s.promoteStateAt = now;
            ++s.promoteStateRetries;
            s.hasState = false;
            s.stateSent = 0;
            const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
            log("lobby %s: %s asks for the copy's fresh state to retry promotion (%u/%u)", l.code.c_str(), s.name.c_str(),
                s.promoteStateRetries, kMaxPromoteStateRetries);
            if (!(m.transfer.active && !m.transfer.complete && !m.transfer.unwanted))
                beginTransfer(m);
            return;
        }
        const uint32_t sealedEnd = m.inputs.firstMissing();
        // one promotion, of a seat that has the state, at a frame near the sealed ones
        if (!s.promote || !s.thin || !s.hasState || s.bot || s.gone || (frame >= sealedEnd && frame - sealedEnd > kHashAheadMax) ||
            frame + kReadyCheckedLag < sealedEnd)
            return;
        // it runs the game from here, but its state is checked as any joiner's before its hashes count: until kJoinerChecks of them past
        // its takeover match the room's (checkJoiner) it is a joiner, outside the quorum, and one that differs refuses it
        const uint32_t from = std::max(frame, sealedEnd);
        s.thin = s.promote = false;
        s.promotedFrom = from;
        s.scenePack.reset(), s.packSeat = 0xFF, s.sceneOut.clear(), s.scenePart = 0, s.sceneFrame = kNoFrame;   // no more of the stream
        s.joiner = true;
        s.hashFrom = kNoFrame;
        s.hashesMatched = 0;
        s.checked = false;
        s.matchedThrough = 0;
        s.joinerHashes.clear();
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        // how long it was on the stream: since its demotion, or for a stream-first joiner since it joined (a member in from the start
        // was never reserved a seat)
        const bool demoted = s.demotedAt != Clock::time_point{};
        const long ms = static_cast<long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - (demoted ? s.demotedAt : s.reservedAt)).count());
        log("lobby %s: %s in seat %d runs the game from frame %u (%ld ms after %s)", l.code.c_str(), s.name.c_str(), si + 1, from, ms,
            demoted ? "its demotion" : "joining on the stream");
        diagEvent(l, "event=promoted player=" + s.name + " seat=" + std::to_string(si) + " frame=" + std::to_string(from) +
                         " ms=" + std::to_string(ms));
    }

    void Server::onRepaired(Match &m, int si, uint32_t frame)
    {
        Slot &s = m.slots[static_cast<size_t>(si)];
        // only the state it was sent counts, once: a later frame would leave its hashes unchecked until then
        if (!s.repairing || !s.hasState || s.gone || s.checkFrom != kNoFrame || frame != s.repairFrame)
            return;
        s.checkFrom = frame;
        s.loadBy = Clock::now() + std::chrono::milliseconds(cfg_.repairLoadMs);   // its hashes from there must match the room's by then
        log("lobby %s: %s's game loaded the copy's state of frame %u", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), s.name.c_str(), frame);
    }

    bool Server::demote(Match &m, size_t si, double behindS)
    {
        Slot &s = m.slots[si];
        auto &c = m.clock;
        if (!s.streamable || s.thin || s.repairing || !cfg_.thinStream || !m.clock.on || cfg_.spectateDelayMs > 0 || !refereeOf(m) || si >= proto::kSceneSeats)
            return false;
        const Clock::time_point now = Clock::now();
        const bool again = s.demotedAt != Clock::time_point{} && now - s.demotedAt < std::chrono::milliseconds(kRedemoteMs);
        // its game holds a state of its own (it can be promoted back once it is at the sealed frames), its hashes count for nothing
        // while it is on the stream, and it is judged as a thin player from now (a grace before, as for one that just started)
        s.thin = true;
        s.promote = !again;
        s.hasState = true;
        s.joiner = false;
        s.joinerHashes.clear();
        s.hashFrom = kNoFrame, s.promotedFrom = 0;   // out of the quorum: no frame waits for a hash of its (a thin seat's are dropped)
        s.scenePack.reset(), s.packSeat = 0xFF, s.sceneOut.clear(), s.scenePart = 0, s.sceneFrame = kNoFrame;   // its stream starts alone
        s.sceneSeat = static_cast<uint8_t>(si);
        s.demotedAt = now;
        s.promoteStateAt = {};
        s.promoteStateRetries = 0;
        c.ranSince[si] = now;
        send(s.peer, proto::kControl, proto::encode(proto::Demote{c.sealed, static_cast<uint8_t>(again ? 1 : 0)}), true);
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        log("lobby %s: %s is %.1f s behind the server clock: on the stream of its seat from frame %u%s", l.code.c_str(), s.name.c_str(), behindS,
            c.sealed, again ? " for the rest of the fight (again within 30 s)" : "");
        char ev[96];
        std::snprintf(ev, sizeof ev, " frame=%u behind_s=%.1f again=%d", c.sealed, behindS, again ? 1 : 0);
        diagEvent(l, "event=demoted player=" + s.name + ev);
        return true;
    }

    void Server::checkJoiner(Match &m, int si)
    {
        Slot &s = m.slots[static_cast<size_t>(si)];
        for (auto it = s.joinerHashes.begin(); it != s.joinerHashes.end();)
        {
            const auto room = m.agreed.find(it->first);
            if (room == m.agreed.end())
            {
                // the room's hash for it is gone (older than what is kept) or not in yet
                it = !m.agreed.empty() && it->first < m.agreed.begin()->first ? s.joinerHashes.erase(it) : std::next(it);
                continue;
            }
            if (room->second != it->second)
            {
                const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
                log("lobby %s: %s's state differs from the fight's on frame %u: refused", l.code.c_str(), s.name.c_str(), it->first);
                diagEvent(l, "event=drop_in_state_differs player=" + s.name + " frame=" + std::to_string(it->first));
                refuse(s.peer, "your game's state differs from the fight's (frame " + std::to_string(it->first) + "); join again to get it anew");
                dropSlot(m, si);
                return;
            }
            if (!s.checked || it->first > s.matchedThrough)   // the same frame again is no new check
            {
                if (it->first >= std::max(s.ownFrom, s.promotedFrom))   // the checks that make it a member: after its takeover (kNoFrame before
                                                                        // it), and a promoted one's after its promotion
                    ++s.hashesMatched;
                s.matchedThrough = it->first;
                s.checked = true;
            }
            it = s.joinerHashes.erase(it);
        }
        if (s.hashesMatched >= kJoinerChecks && !s.bot)
        {
            s.joiner = false;
            s.repairing = false, s.loadBy = {};   // a repaired one: back in step
            s.hashFrom = s.lastHash + 1u;
            log("lobby %s: %s's state matches the fight's: a member like the others", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(),
                s.name.c_str());
        }
    }

    void Server::tickJoiners(Match &m)
    {
        const Clock::time_point now = Clock::now();
        const bool seated = std::any_of(m.slots.begin(), m.slots.end(), [](const Slot &s) { return !s.gone && !s.bot; });
        // seated joiners with no member left to check them against are the fight's players now: trusted, as a lone member is, so one
        // of them can send its state to the next joiner (with copyStallKeepsSeats, not one being repaired while the copy is there: the
        // copy's state is its way back)
        const bool copy = cfg_.copyStallKeepsSeats && refereeOf(m) != nullptr;
        if (std::none_of(m.slots.begin(), m.slots.end(), [](const Slot &s) { return !s.gone && !s.bot && !s.joiner; }))
            for (Slot &s : m.slots)
                if (s.joiner && !s.bot && !s.gone && !(s.repairing && copy))
                {
                    s.joiner = false;
                    s.repairing = false, s.loadBy = {};
                    s.hashFrom = s.lastHash + 1u;
                    log("lobby %s: %s is the fight's only player left: a member", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), s.name.c_str());
                }
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            Slot &s = m.slots[i];
            if (s.repairing && !s.gone && s.loadBy != Clock::time_point{} && now > s.loadBy)
            {
                log("lobby %s: %s's game did not load the copy's state, or match the room's after, within %d ms",
                    lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), s.name.c_str(), cfg_.repairLoadMs);
                takeOutOnDesync(m, static_cast<int>(i), s.repairFrame, "");   // not repaired twice: out
                continue;
            }
            if (!s.joiner || !s.bot)
                continue;
            const bool late = now - s.reservedAt > std::chrono::milliseconds(cfg_.dropInLimitMs);
            if (!late && seated)
                continue;
            const std::string why = late ? "you could not catch up with the fight in time; try joining again"
                                         : "everyone in the fight left; the world starts over";
            log("lobby %s: %s refused (%s)", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), s.name.c_str(), why.c_str());
            if (s.peer)
                refuse(s.peer, why);
            if (!s.gone)
                dropSlot(m, static_cast<int>(i));
            else   // reserved, never reached the fight
            {
                const std::string name = s.name;
                releaseSeat(m, s);
                leaveWorldMember(m.lobby, name);
            }
        }
    }

    // a joiner or a watcher that reached the started fight: the room's delay and names (Start), and the seats of 1 to 4 that already left,
    // neutral from their drop frames as the members know them
    void Server::sendStartAndDrops(Match &m, const Slot &s)
    {
        proto::Start st;
        st.delay = m.delay;
        for (const Slot &o : m.slots)
            st.names.push_back(o.name);
        send(s.peer, proto::kControl, proto::encode(st), true);
        for (size_t q = 0; q < m.slots.size(); ++q)
            if (m.slots[q].gone && !m.slots[q].bot && m.inputs.dropFrame(static_cast<int>(q)) != 0xFFFFFFFFu)
                send(s.peer, proto::kControl, proto::encode(proto::Drop{static_cast<uint8_t>(q), m.inputs.dropFrame(static_cast<int>(q))}), true);
    }

    void Server::attachJoiner(Match &m, Slot &s)
    {
        s.gone = false;
        s.advised = s.path = m.delay;
        sendStartAndDrops(m, s);
        if (s.thin)   // no state: its inputs from the frame being sealed, which it is told (its timeline starts there)
        {
            // a stream-first joiner's game takes the state all the same: one on its way already may be of an earlier frame, so its
            // inputs start there (a new one is asked past the frame being sealed: beginTransfer leaves its start)
            const bool atFight = s.promote && cfg_.stateAtFight;   // its state is asked once its game is at the fight (askStateAtFight)
            const bool shares = s.promote && !atFight && m.transfer.active && !m.transfer.complete && !m.transfer.unwanted;
            const uint32_t from = shares ? std::min(m.inputs.firstMissing(), m.transfer.asked) : m.inputs.firstMissing();
            s.need.assign(m.slots.size(), from);
            s.sent = s.need;
            send(s.peer, proto::kControl, proto::encode(proto::ThinStart{from}), true);
            if (!s.promote)
                return;
            if (atFight)
            {
                s.asksAtFight = true, s.stateFloor = from, s.stateSent = 0;
                return;
            }
            if (shares)
                s.stateSent = 0;
            else
                beginTransfer(m);
            return;
        }
        if (m.transfer.active && !m.transfer.complete && !m.transfer.unwanted)
        {
            s.need.assign(m.slots.size(), m.transfer.asked);
            s.sent = s.need;
            s.stateSent = 0;
        }
        else
            beginTransfer(m);   // a joiner takes a seat the live room checks, so it gets a fresh state, never the cached one
    }

    // a kept state given to a watcher puts it that far behind the fight: past half the lag limit it would soon be dropped for it
    std::chrono::milliseconds Server::stateCacheLife() const
    {
        return std::chrono::milliseconds(std::min(cfg_.stateCacheMs, cfg_.watchBehindMs / 2));
    }

    // the first frame a watcher lacks (kNoFrame: a mid-fight watcher not attached yet, which holds nothing back); a seat that left counts
    // no further than its drop frame, past which it has no inputs to ack
    uint32_t Server::watcherNeed(const Match &m, const Slot &w) const
    {
        uint32_t need = kNoFrame;
        for (size_t q = 0; q < w.need.size(); ++q)
        {
            const uint32_t drop = m.inputs.dropFrame(static_cast<int>(q));
            if (drop == 0xFFFFFFFFu || w.need[q] < drop)
                need = std::min(need, w.need[q]);
        }
        return need;
    }

    bool Server::stateOldEnough(const Match &m) const
    {
        return m.transfer.cached && Clock::now() - m.transfer.cachedAt >= std::chrono::milliseconds(cfg_.spectateDelayMs);
    }

    void Server::attachWatcher(Match &m, Slot &s)
    {
        sendStartAndDrops(m, s);
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        if (!s.joiner)   // in from the first frame: its inputs start at 0
        {
            diagEvent(l, "event=watch_attached player=" + s.name + " from=0");
            return;
        }
        Match::Transfer &t = m.transfer;
        if (t.cached && Clock::now() - t.cachedAt > stateCacheLife())   // too old to watch from: the watcher gets a fresh one
            t = Match::Transfer{};
        if (cfg_.spectateDelayMs > 0 && !stateOldEnough(m))   // the kept state went while it was on its way: never the live one
            return dropWatcher(m, static_cast<size_t>(&s - m.watchers.data()), "watch-unsupported the fight has no state old enough to show; watch again");
        if (t.cached)
        {
            s.need.assign(m.slots.size(), t.frame);
            s.sent = s.need;
            s.stateSent = 0;
            log("lobby %s: %s gets the kept state of frame %u", l.code.c_str(), s.name.c_str(), t.frame);
            diagEvent(l, "event=watch_attached player=" + s.name + " from=" + std::to_string(t.frame) + " cached=1");
            return;
        }
        if (t.active && !t.complete)
        {
            t.unwanted = false;
            s.need.assign(m.slots.size(), t.asked);
            s.sent = s.need;
            s.stateSent = 0;
        }
        else
            beginTransfer(m);
        diagEvent(l, "event=watch_attached player=" + s.name + " from=" + std::to_string(t.active ? t.asked : 0u));
    }

    bool Server::carriesTransfer(const Match &m, size_t slot) const
    {
        const Slot &s = m.slots[slot];
        if ((s.joiner || s.promote) && !s.hasState && s.stateSent > 0)   // the state on its way to it
            return true;
        if (m.transfer.active)   // a donor still sending its copy
            for (const Match::Transfer::Copy &c : m.transfer.copies)
                if (c.donor == static_cast<int>(slot) && !c.complete)
                    return true;
        return false;
    }

    std::vector<Server::Slot *> Server::stateWaiters(Match &m)
    {
        std::vector<Slot *> out;
        for (Slot &s : m.slots)
            if ((s.joiner || s.promote) && s.peer && !s.gone && !s.hasState && (!s.thin || s.promote) && servesAtFight(m, s))   // a thin player needs none
                out.push_back(&s);
        for (Slot &w : m.watchers)
            if (w.joiner && w.peer && !w.gone && !w.hasState)
                out.push_back(&w);
        return out;
    }

    // ServerConfig::stateAtFight: a stream-first joiner waits for no state until it is asked for (askStateAtFight); everyone else as
    // without it
    bool Server::servesAtFight(const Match &, const Slot &s) const
    {
        return !s.asksAtFight;
    }

    // ServerConfig::stateAtFight: a stream-first joiner whose game reached the fight (its first sample) and has no state is asked for one
    // once (atFightAsk): it shares the transfer on its way or the kept state when that is of a frame it reaches, else it waits for the
    // one of an earlier frame to end (or for the kept one's takers), then a new transfer is begun. Asked once, it is a waiter as any
    // other: a transfer that finds no donor refuses it as at a join, and nothing asks again each tick
    void Server::askStateAtFight(Match &m)
    {
        Match::Transfer &t = m.transfer;
        for (Slot &s : m.slots)
        {
            if (!s.asksAtFight || !s.promote || !s.thin || !s.peer || s.gone || s.hasState || s.sceneHeld)
                continue;
            const bool keptInUse = t.cached && !stateWaiters(m).empty();   // (this joiner is no waiter yet)
            switch (atFightAsk({t.active, t.complete, t.cached, t.unwanted, t.asked}, s.stateFloor, keptInUse))
            {
            case AtFightAsk::Wait:
                continue;
            case AtFightAsk::Share:
                s.asksAtFight = false;
                continue;
            case AtFightAsk::Kept:
                s.asksAtFight = false;
                continue;
            case AtFightAsk::Begin:
                s.asksAtFight = false;
                return beginTransfer(m);
            }
        }
    }

    uint32_t Server::watcherRelayEnd(const Match &m, const Slot &w, size_t q) const
    {
        const uint32_t have = m.inputs.nextMissing(static_cast<int>(q));
        // a seat that left has every input it will have (up to its drop frame): it is held back from the room's frontier, not from its own
        // frozen one, or the watchers would wait for its last frames forever
        const uint32_t room = m.inputs.firstMissing();
        const uint32_t from = m.inputs.dropFrame(static_cast<int>(q)) <= have && room != kNoFrame ? std::max(have, room) : have;
        const Match::ClockState &c = m.clock;
        const uint32_t late = w.referee || w.lateCopy ? 0u : proto::framesSpanning(cfg_.spectateDelayMs, from, m.step, c.stepFrom, c.stepBefore, c.stepTo);
        return std::min({have, from > late ? from - late : 0u, stepHold(m, w)});
    }

    void Server::checkWatcher(Match &m, size_t wi)
    {
        Slot &w = m.watchers[wi];
        for (auto it = w.joinerHashes.begin(); it != w.joinerHashes.end();)
        {
            const auto room = m.agreed.find(it->first);
            if (room == m.agreed.end())
            {
                it = !m.agreed.empty() && it->first < m.agreed.begin()->first ? w.joinerHashes.erase(it) : std::next(it);
                continue;
            }
            if (room->second != it->second)
            {
                const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
                log("lobby %s: %s's state differs from the fight's on frame %u: it stops watching", l.code.c_str(), w.name.c_str(), it->first);
                diagEvent(l, "event=watch_state_differs player=" + w.name + " frame=" + std::to_string(it->first));
                return dropWatcher(m, wi, "your game's state differs from the fight's (frame " + std::to_string(it->first) + "); watch again to get it anew",
                                   it->first);
            }
            const bool caughtUp = it->first + kCopyCaughtUpFrames >= m.agreed.rbegin()->first;
            it = w.joinerHashes.erase(it);
            if (w.lateCopy && caughtUp && ++w.hashesMatched >= kJoinerChecks)
            {
                if (w.stateTrusted)
                    return makeReferee(m, wi);
                if (w.hashesMatched == kJoinerChecks)   // said once: it holds the room's state, but one member's while others vote
                {
                    const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
                    log("lobby %s: the server's copy holds the fight's state, which one member sent while others vote: it only reports",
                        l.code.c_str());
                    diagEvent(l, "event=sim_untrusted frame=" + std::to_string(w.lastHash));
                }
            }
        }
    }

    bool Server::onlyVoter(const Match &m, int si) const
    {
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            const Slot &s = m.slots[i];
            if (static_cast<int>(i) != si && !s.gone && !s.bot && s.hashFrom != kNoFrame)
                return false;
        }
        return si >= 0 && static_cast<size_t>(si) < m.slots.size();
    }

    void Server::makeReferee(Match &m, size_t wi)
    {
        Slot &w = m.watchers[wi];
        w.lateCopy = w.joiner = false;
        w.referee = true;
        m.referee = static_cast<int>(wi);
        m.refereeLate = false, m.copyGoneAt = {}, m.copyRestarting = false;   // a new copy draws the seats kept when the last one left
        m.sceneSeatsTo = -1;   // told them again (sendScenes): it may hold the last copy's place in the watchers
        m.sceneBase = m.sceneTop;
        for (const auto &[frame, hash] : w.joinerHashes)   // the frames not judged yet wait for the referee's hash: these are it
            m.refereeHashes[frame] = Match::SlotHash{hash, {}};
        w.joinerHashes.clear();
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        log("lobby %s: the server's copy holds the fight's state: it referees from frame %u", l.code.c_str(), w.lastHash);
        diagEvent(l, "event=sim_referee frame=" + std::to_string(w.lastHash));
        checkHashes(m);
    }

    void Server::tickWatchers(Match &m)
    {
        const Clock::time_point now = Clock::now();
        // ServerConfig::copyStallKeepsSeats: a copy late for copyLostMs is out; the seats kept when it left that still have not said
        // they run their game by then go too
        if (m.refereeLate && now - m.refereeLateSince > std::chrono::milliseconds(cfg_.copyLostMs))
            dropReferee(m, "behind (late for " + std::to_string(cfg_.copyLostMs) + " ms)");
        // (ServerConfig::copyRestart: the thin seats waiting for a copy started again that did not draw for them by then go)
        if (m.copyGoneAt != Clock::time_point{} && now - m.copyGoneAt > std::chrono::milliseconds(cfg_.copyLostMs))
        {
            m.copyGoneAt = {};
            if (m.copyRestarting)
            {
                m.copyRestarting = false;
                dropThinSpectators(m, "the server's drawing of this fight did not come back in time; watch again");
                dropThinPlayers(m, "the server's drawing of this fight did not come back in time; join again");
            }
            else
                dropThinPlayers(m, "the server's drawing of this fight stopped and your game did not take over in time; join again");
        }
        Match::Transfer &t = m.transfer;
        if (t.cached && now - t.cachedAt > stateCacheLife())
        {
            log("lobby %s: the kept state of frame %u expired", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), t.frame);
            t = Match::Transfer{};
        }
        uint32_t newest = 0;
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (!m.slots[i].gone || m.slots[i].bot)
                newest = std::max(newest, m.inputs.nextMissing(static_cast<int>(i)));
        // what the delay holds back is not lag
        const uint32_t late = proto::framesSpanning(cfg_.spectateDelayMs, newest, m.step, m.clock.stepFrom, m.clock.stepBefore, m.clock.stepTo);
        newest = newest > late ? newest - late : 0u;
        const uint32_t limit = proto::framesSpanning(cfg_.watchBehindMs, newest, m.step, m.clock.stepFrom, m.clock.stepBefore, m.clock.stepTo);
        for (size_t wi = 0; wi < m.watchers.size(); ++wi)
        {
            Slot &w = m.watchers[wi];
            if (w.gone)
                continue;
            const uint32_t need = watcherNeed(m, w);
            if (need != kNoFrame && newest > need && newest - need > limit)
                dropWatcher(m, wi, "watch-behind your connection fell " + std::to_string(cfg_.watchBehindMs / 1000) +
                                       " s behind the fight; watch again");
            else if (!w.peer && now - w.reservedAt > std::chrono::milliseconds(cfg_.joinTimeoutMs))
                dropWatcher(m, wi, "you did not reach the fight in time; watch again");
        }
    }

    void Server::dropWatcher(Match &m, size_t wi, const std::string &why, uint32_t desyncFrame)
    {
        Slot &w = m.watchers[wi];
        if (w.gone)
            return;
        w.gone = true;
        w.endedAt = Clock::now();
        const bool told = static_cast<bool>(w.peer);
        if (w.peer)
        {
            if (desyncFrame != kNoFrame)
            {
                send(w.peer, proto::kControl, proto::encode(proto::Desync{desyncFrame, why}), true);
                if (w.peer.enet)
                    enet_peer_disconnect_later(w.peer.enet, 0);
                else
                    w.peer.ws->link->closeGracefully();
            }
            else
                refuse(w.peer, why);
            w.peer = {};
        }
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        if (w.referee || w.lateCopy)   // the server's own copy: the fight goes on as without it (its process ends once refused, or with the match)
        {
            m.referee = -1;
            m.refereeHashes.clear();
            m.refereeWaits.clear();
            m.rejudge = true;
            m.refereeLate = false;
            m.lateHolders.clear();
            // ServerConfig::copyRestart: another copy starts on the next tick (tickCopies; never from here, where a caller may hold a
            // watcher), and the thin seats wait for its drawing, counted from the first copy that left
            const bool restart = cfg_.copyRestart && m.started && m.copyRestarts < kCopyRestarts && copyCanStart();
            if (restart)
            {
                if (!m.copyRestarting)
                    m.copyGoneAt = Clock::now();
                m.copyRestartDue = m.copyRestarting = true;
            }
            else
                m.copyGoneAt = cfg_.copyStallKeepsSeats ? Clock::now() : Clock::time_point{}, m.copyRestarting = false;
            log("lobby %s: the server's copy of the fight is out after deciding %u frame(s) of hashes%s%s", l.code.c_str(), m.refereed,
                why.empty() ? "" : ": ", why.c_str());
            diagEvent(l, "event=sim_gone refereed=" + std::to_string(m.refereed) + (why.empty() ? std::string() : " why=" + why.substr(0, why.find(' '))));
            // one told its state differs ends by itself, writing what it keeps for a desync first; any other is stopped now
            retireCopy(m, told && desyncFrame != kNoFrame ? kCopyToldMs : 0);
            for (size_t seat = 0; seat < proto::kMaxSeats; ++seat)   // its drawing goes with it: a thin spectator can watch again, as a plain one
                m.scene[seat].reset(), m.sceneFrame[seat] = kNoFrame, m.sceneIn[seat] = {};
            if (restart)
                return;
            dropThinSpectators(m, "the server's drawing of this fight stopped; watch again");
            // a thin player sees nothing without it; with copyStallKeepsSeats a seat whose game runs stays (tickWatchers)
            dropThinPlayers(m, "the server's drawing of this fight stopped; join again", cfg_.copyStallKeepsSeats);
            return;
        }
        log("lobby %s: %s stopped watching%s%s", l.code.c_str(), w.name.c_str(), why.empty() ? "" : ": ", why.c_str());
        diagEvent(l, "event=watch_left player=" + w.name + (why.empty() ? "" : " why=" + why.substr(0, why.find(' '))));
        if (l.world)   // whoever leaves a world fight leaves the world's lobby too (its page comes back by itself)
        {
            leaveWorldMember(m.lobby, w.name, true);
            sendWorld(m.lobby);
        }
    }

    void Server::dropWatchers(Match &m, const std::string &why)
    {
        for (size_t wi = 0; wi < m.watchers.size(); ++wi)
            dropWatcher(m, wi, why);
    }

    void Server::dropThinSpectators(Match &m, const std::string &why)
    {
        for (size_t wi = 0; wi < m.watchers.size(); ++wi)
            if (m.watchers[wi].thin && !m.watchers[wi].gone)
                dropWatcher(m, wi, why);
    }

    bool Server::sendingState(const Match &m, int si) const
    {
        const Match::Transfer &t = m.transfer;
        return t.active && !t.complete &&
               std::any_of(t.copies.begin(), t.copies.end(), [si](const Match::Transfer::Copy &c) { return c.donor == si && !c.complete; });
    }

    bool Server::pastClockLimit(const Match &m, size_t si) const
    {
        const Match::ClockState &c = m.clock;
        if (!m.clock.on || !c.moving || si >= m.slots.size())
            return false;
        const uint32_t limit = proto::framesSpanning(cfg_.clockBehindMs, c.sealed, m.step, c.stepFrom, c.stepBefore, c.stepTo);
        const uint32_t next = std::min(c.proposals[si].next(), watcherNeed(m, m.slots[si]));
        return c.sealed > next + limit;
    }

    int Server::pickDonor(const Match &m, const std::vector<int> &skip, bool pastLimit) const
    {
        int best = -1;
        auto trail = [](const Slot &s) { return s.window.behindSamples ? s.window.behindSum / s.window.behindSamples : 0.0; };
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            const Slot &s = m.slots[i];
            const auto &tried = m.transfer.tried;
            const int si = static_cast<int>(i);
            // nor one that missed the timeout before, nor (unless nobody else can) one already behind the clock: asking it makes the joiner wait
            if (!s.peer || s.gone || s.bot || s.joiner || s.thin || s.away || s.noDonor || (!pastLimit && pastClockLimit(m, i)) ||
                std::find(tried.begin(), tried.end(), si) != tried.end() || std::find(skip.begin(), skip.end(), si) != skip.end())
                continue;
            if (best < 0)
            {
                best = si;
                continue;
            }
            const Slot &b = m.slots[static_cast<size_t>(best)];
            const auto key = [&](const Slot &x) { return std::make_tuple(x.halfRate, trail(x), rttOf(x.peer)); };
            if (key(s) < key(b))
                best = si;
        }
        return best;
    }

    void Server::refuseWaitingJoiners(Match &m, const std::string &why)
    {
        Match::Transfer &t = m.transfer;
        t = Match::Transfer{};
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (m.slots[i].joiner && m.slots[i].peer && !m.slots[i].gone && !m.slots[i].hasState && !m.slots[i].thin)   // (a thin one takes none)
            {
                refuse(m.slots[i].peer, why);
                dropSlot(m, static_cast<int>(i));
            }
        // a demoted member's fresh-state request (onPromote, Promote{kNoFrame}) goes with the transfer: the seat keeps the state of its own
        // it had before it asked, so the next transfer, for someone else, is not sent to it too. Its game stops waiting on its own
        // (StateWaitWatch) and may ask again after the cooldown
        for (Slot &s : m.slots)
            if (s.thin && s.promote && s.demotedAt != Clock::time_point{} && !s.hasState && !s.gone)
            {
                s.hasState = true;
                s.stateSent = 0;
                log("lobby %s: %s's request for a fresh state is dropped: %s", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), s.name.c_str(), why.c_str());
            }
        for (size_t wi = 0; wi < m.watchers.size(); ++wi)
            if (m.watchers[wi].joiner && m.watchers[wi].peer && !m.watchers[wi].gone && !m.watchers[wi].hasState)
                dropWatcher(m, wi, why);
    }

    void Server::beginTransfer(Match &m, size_t donors)
    {
        Match::Transfer &t = m.transfer;
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        t.active = t.complete = t.cached = t.unwanted = t.trusted = false;
        t.bytes.clear();
        t.copies.clear();
        const std::vector<Slot *> waiting = stateWaiters(m);
        if (waiting.empty())
        {
            t.tried.clear();
            return;
        }
        // the server's own copy alone while it runs (its state is the server's computation: nothing to compare it with), else members
        std::vector<int> picked;
        if (const Slot *copy = refereeOf(m); copy && copy->peer && !m.refereeLate && std::find(t.tried.begin(), t.tried.end(), kRefereeDonor) == t.tried.end())
            picked.push_back(kRefereeDonor);
        else
            for (int d; picked.size() < donors && (d = pickDonor(m, picked)) >= 0;)
                picked.push_back(d);
        if (picked.empty())   // every member is past the clock's limit (slow devices, an upload just ended): one of them rather than nobody
            if (const int d = pickDonor(m, picked, true); d >= 0)
                picked.push_back(d);
        // members being repaired with the copy's state while it is late (a returning copy upheld against a lone member): its state, once it
        // caught up
        const bool repairsOnly = std::all_of(waiting.begin(), waiting.end(), [](const Slot *s) { return s->repairing; });
        if (picked.empty() && repairsOnly && m.refereeLate && refereeOf(m) && refereeOf(m)->peer)
        {
            m.transferWaitsForCopy = true;
            log("lobby %s: the state for %zu member(s) being repaired waits for the server's copy to catch up", l.code.c_str(), waiting.size());
            return;
        }
        if (picked.empty())
        {
            log("lobby %s: no member can send the fight's state to %zu joiner(s)", l.code.c_str(), waiting.size());
            return refuseWaitingJoiners(m, "no player in the fight could send its state; try again");
        }
        t.active = true;
        // ahead of the newest every input has reached by kTransferLead plus the most any donor runs past it (its rollback budget) and its
        // round trip in frames (an ask lost on the way comes again a round trip later), so that no donor is past the frame when the ask
        // reaches it: every donor saves that very frame, and their encoded states (each relative to the same first frame) come out byte
        // for byte
        uint32_t lead = kTransferLead;
        for (int d : picked)
        {
            const Slot &s = *donorSlot(m, d);
            const auto rttFrames = static_cast<uint32_t>(std::ceil(rttOf(s.peer) / proto::frameMs(m.step)));
            lead = std::max(lead, kTransferLead + s.budget + rttFrames);
        }
        t.asked = m.inputs.firstMissing() + lead;
        t.frame = t.total = 0;
        t.askedAt = Clock::now();
        t.reachedAt = {};
        for (Slot *s : waiting)
        {
            // a stream-first joiner's inputs already run from before the frame asked (attachJoiner), and a member being repaired runs on
            // with the inputs it already gets, from the state's frame
            if (!s->promote && !s->repairing)
            {
                s->need.assign(m.slots.size(), t.asked);
                s->sent = s->need;
            }
            s->loadBy = {};   // a member being repaired: its deadline runs from when this state is whole
            s->stateSent = 0;
        }
        std::string names;
        for (int d : picked)
        {
            t.copies.push_back({d, 0, {}, false});
            send(donorSlot(m, d)->peer, proto::kControl, proto::encode(proto::SnapshotAsk{t.asked}), true);
            names += (names.empty() ? "" : ",") + donorSlot(m, d)->name;
        }
        log("lobby %s: %s send%s the fight's state at frame %u for %zu joiner(s)", l.code.c_str(), names.c_str(), picked.size() > 1 ? "" : "s",
            t.asked, waiting.size());
        diagEvent(l, "event=drop_in_state_asked donors=" + names + " frame=" + std::to_string(t.asked));
    }

    void Server::onSnapshotPart(Match &m, int si, const proto::SnapshotPart &part)
    {
        // a member's connection carried part of a state (RttGate), whether or not this transfer still wants it: an upload the server
        // gave up on still runs on that connection
        if (si >= 0 && static_cast<size_t>(si) < m.slots.size())
            m.slots[static_cast<size_t>(si)].rttGate.carried(
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
        Match::Transfer &t = m.transfer;
        const auto copy = std::find_if(t.copies.begin(), t.copies.end(), [si](const Match::Transfer::Copy &c) { return c.donor == si; });
        if (!t.active || t.complete || copy == t.copies.end() || copy->complete || part.frame != t.asked)
            return;
        if (copy->bytes.empty() && part.offset == 0)
            copy->total = part.total;
        if (part.total != copy->total || part.offset != copy->bytes.size())
            return;
        copy->bytes.insert(copy->bytes.end(), part.data.begin(), part.data.end());
        if (copy->bytes.size() < copy->total)
            return;
        copy->complete = true;
        settleTransfer(m);
    }

    void Server::settleTransfer(Match &m)
    {
        Match::Transfer &t = m.transfer;
        if (std::any_of(t.copies.begin(), t.copies.end(), [](const Match::Transfer::Copy &c) { return !c.complete; }))
            return;
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        // the state two donors sent alike (a lone member's when it was the only one that could send it)
        Match::Transfer::Copy *agreed = t.copies.size() == 1 ? &t.copies[0] : nullptr;
        size_t alike = 1;
        for (size_t i = 0; i < t.copies.size() && !agreed; ++i)
        {
            alike = static_cast<size_t>(std::count_if(t.copies.begin(), t.copies.end(),
                                                      [&](const Match::Transfer::Copy &c) { return c.bytes == t.copies[i].bytes; }));
            if (alike >= 2)
                agreed = &t.copies[i];
        }
        if (!agreed)
        {
            std::vector<int> asked;
            for (const auto &c : t.copies)
                asked.push_back(c.donor);
            const bool another = pickDonor(m, asked) >= 0;
            log("lobby %s: the %zu donors' states at frame %u disagree%s", l.code.c_str(), t.copies.size(), t.asked,
                another ? "; asking one more" : "");
            diagEvent(l, "event=drop_in_state_disagree frame=" + std::to_string(t.asked) + " donors=" + std::to_string(t.copies.size()));
            if (another && t.copies.size() < kMaxDonors)
                return beginTransfer(m, t.copies.size() + 1);
            return refuseWaitingJoiners(m, "the players in the fight disagree on its state; try again later");
        }
        const size_t donors = t.copies.size();
        t.trusted = alike >= 2 || agreed->donor == kRefereeDonor || onlyVoter(m, agreed->donor);
        t.bytes = std::move(agreed->bytes);   // one copy of the state is all the server keeps from here on
        t.frame = t.asked;
        t.total = agreed->total;
        t.complete = true;
        t.copies.clear();
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t.askedAt).count();
        log("lobby %s: the fight's state at frame %u arrived (%u bytes, %.0f ms, %zu of %zu donor(s) alike)", l.code.c_str(), t.frame, t.total, ms,
            alike, donors);
        diagEvent(l, "event=drop_in_state frame=" + std::to_string(t.frame) + " bytes=" + std::to_string(t.total) + " ms=" +
                         std::to_string(static_cast<long>(ms)) + " alike=" + std::to_string(alike) + "/" + std::to_string(donors));
    }

    // once everyone waiting has the state it is kept for the next watcher (stateCacheMs, with the inputs from its frame), or let go
    void Server::keepOrDropState(Match &m)
    {
        Match::Transfer &t = m.transfer;
        if (t.complete && cfg_.stateCacheMs > 0 && !t.cached)
        {
            t.active = false;
            t.cached = true;
            t.cachedAt = Clock::now();
            t.copies.clear();
            t.tried.clear();
            return;
        }
        if (!t.cached)
            t = Match::Transfer{};
    }

    void Server::tickTransfer(Match &m)
    {
        askStateAtFight(m);
        Match::Transfer &t = m.transfer;
        if (!t.active && !t.cached)
            return;
        const std::vector<Slot *> waiting = stateWaiters(m);
        if (waiting.empty())
        {
            // every joiner it was for left (or has it): kept for the next watcher when complete. One still on its way runs on while the
            // cache would keep it (a watcher that leaves and comes back costs the donors no second upload), unless its donors are late
            const bool late = t.reachedAt != Clock::time_point{} && Clock::now() - t.reachedAt > std::chrono::milliseconds(cfg_.snapshotTimeoutMs);
            if (t.active && (t.complete || cfg_.stateCacheMs <= 0 || late))
                keepOrDropState(m);
            else if (t.active)
            {
                t.unwanted = true;
                if (t.reachedAt == Clock::time_point{} && m.inputs.firstMissing() > t.asked)
                    t.reachedAt = Clock::now();
            }
            return;
        }
        if (!t.complete)
        {
            const Clock::time_point now = Clock::now();
            if (t.reachedAt == Clock::time_point{} && m.inputs.firstMissing() > t.asked)
                t.reachedAt = now;
            const bool late = t.reachedAt != Clock::time_point{} && now - t.reachedAt > std::chrono::milliseconds(cfg_.snapshotTimeoutMs);
            bool failed = false, copyFailed = false;
            for (const auto &c : t.copies)
            {
                const Slot *d = donorSlot(m, c.donor);   // null: the server's copy is out of the fight
                if (c.complete || (d && d->peer && !d->gone && !late))
                    continue;
                log("lobby %s: %s did not send the fight's state; asking again without it", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(),
                    d ? d->name.c_str() : "the server's copy");
                t.tried.push_back(c.donor);
                if (c.donor >= 0 && static_cast<size_t>(c.donor) < m.slots.size())   // a member: never asked again this fight
                    m.slots[static_cast<size_t>(c.donor)].noDonor = true;
                failed = true;
                copyFailed = copyFailed || c.donor == kRefereeDonor;
            }
            if (failed)   // members in the copy's place give it two by two, as without it
                return beginTransfer(m, copyFailed ? 2u : t.copies.size());
            return;
        }
        bool left = false;
        for (Slot *s : waiting)
        {
            // as fast as the receiver's connection takes it (no send waits on a peer: what the system can't take now waits in its link)
            if (s->repairing && s->loadBy == Clock::time_point{})   // the state is whole: it has repairLoadMs to take and load it (onRepaired)
                s->repairFrame = t.frame, s->loadBy = Clock::now() + std::chrono::milliseconds(cfg_.repairLoadMs);
            while ((s->stateSent < t.bytes.size() || (t.complete && !s->hasState)) && caughtUp(s->peer))
            {
                proto::SnapshotPart p;
                p.frame = t.frame, p.total = t.total, p.offset = s->stateSent;
                const size_t end = std::min(t.bytes.size(), static_cast<size_t>(s->stateSent) + proto::kSnapshotPartBytes);
                p.data.assign(t.bytes.begin() + s->stateSent, t.bytes.begin() + static_cast<std::ptrdiff_t>(end));
                send(s->peer, proto::kControl, proto::encode(p), true);
                s->stateSent = static_cast<uint32_t>(end);
                s->hasState = t.complete && s->stateSent == t.total;
                if (s->hasState)   // the state it loads, and only that one, says whether a copy started mid-fight may referee
                    s->stateTrusted = t.trusted;
                // its connection carries this part (RttGate), even when the whole state goes between two ticks
                s->rttGate.carried(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
            }
            left = left || !s->hasState;
        }
        if (t.complete && !left)
            keepOrDropState(m);   // everyone has it: kept for the next watcher, or the state's memory goes back
    }

    std::string Server::banError(Lobby &l, const Conn &c, const std::string &name)
    {
        const auto now = Clock::now();
        l.bans.erase(std::remove_if(l.bans.begin(), l.bans.end(), [now](const Lobby::Ban &b) { return b.until <= now; }), l.bans.end());
        for (const Lobby::Ban &b : l.bans)
            if (b.name == name || (!b.address.empty() && b.address == c.address))
                return "ERROR you were removed from this lobby; try again in " +
                       std::to_string((std::chrono::duration_cast<std::chrono::milliseconds>(b.until - now).count() + 999) / 1000) + " s";
        return {};
    }

    wotm::worldstages::BigMapPlay Server::bigMapNextFight(const Conn &c, const Lobby &l, const std::string &stage, bool watcher) const
    {
        namespace ws = wotm::worldstages;
        if (!l.world || !ws::isBigMap(bigMapList_, stage))   // a lobby of its own plays the stock version
            return ws::BigMapPlay::plays;
        // as thinPlayerFor and thinFor will judge it at the fight's first frame, with a copy that can start
        ws::BigMapFacts f;
        f.ramMb = c.ramMb, f.halfRate = c.halfRate;
        f.asksStream = watcher ? c.thin && c.wire >= proto::kWireThin
                               : c.wire >= proto::kWireThinPlayer && (c.thin || (c.promote && c.wire >= proto::kWireStreamFirst));
        f.worldStreams = l.world && cfg_.thinStream && cfg_.spectateDelayMs == 0 && (watcher || cfg_.serverClock);
        f.copyCanStart = copyCanStart();
        return ws::bigMapPlay(f);
    }

    wotm::worldstages::BigMapPlay Server::bigMapJoinFight(const Conn &c, const Lobby &l, bool watcher, int seat) const
    {
        namespace ws = wotm::worldstages;
        if (!l.match || !l.match->bigMap)   // no fight, or one on the city's stock version
            return ws::BigMapPlay::plays;
        // as the fight would take it now: thin as thinFor (a watcher) or thinPlayerFor (its seat) say, with a copy that draws the fight
        const Match &m = *l.match;
        ws::BigMapFacts f;
        f.ramMb = c.ramMb, f.halfRate = c.halfRate, f.fight = ws::BigMapFight::running;
        f.thin = watcher ? thinFor(l, m, c) : seat >= 0 && thinPlayerFor(m, c, static_cast<size_t>(seat), true, true);
        f.copyDraws = refereeOf(m) != nullptr || m.copyRestarting;
        return ws::bigMapPlay(f);
    }

    wotm::worldstages::BigMapPlay Server::bigMapHeldSeat(const Conn &c, const Lobby &l, const Match &m, int seat) const
    {
        namespace ws = wotm::worldstages;
        if (!m.bigMap)   // a fight on the city's stock version
            return ws::BigMapPlay::plays;
        // its seat as the fight has it: thin, with a copy that draws the fight (one that can start, for a fight being made; live, or
        // restarting: its thin seats wait for it)
        const bool making = l.match.get() != &m;
        if (seat < 0 && c.lobby == static_cast<int>(&l - lobbies_.data()) && !c.name.empty())
            for (size_t i = 0; i < m.slots.size(); ++i)
                if (const Slot &s = m.slots[i]; !s.gone && !s.bot && s.name == c.name)
                    seat = static_cast<int>(i);
        ws::BigMapFacts f;
        f.ramMb = c.ramMb, f.halfRate = c.halfRate, f.fight = making ? ws::BigMapFight::making : ws::BigMapFight::running;
        f.thin = seat >= 0 && static_cast<size_t>(seat) < m.slots.size() && m.slots[static_cast<size_t>(seat)].thin;
        f.copyDraws = making ? copyCanStart() : refereeOf(m) != nullptr || m.copyRestarting;
        return ws::bigMapPlay(f);
    }

    std::string Server::bigMapRefusalFor(const Conn &c, const Lobby &l, const std::string &stage, wotm::worldstages::BigMapPlay why) const
    {
        return why == wotm::worldstages::BigMapPlay::plays ? "" : "ERROR " + wotm::worldstages::bigMapRefusal(stage, l.world, c.ramMb, why);
    }

    std::string Server::admitError(Lobby &l, const Conn &c, const std::string &name, size_t seats, int monster)
    {
        if (const std::string banned = banError(l, c, name); !banned.empty())
            return banned;
        // the seat a joiner takes in a fight in progress (its monster's, or a bot's), which the copy must draw for a 30 Hz device
        const int seat = l.world && l.match && !l.match->restartsOnJoin() && monster >= 0 ? takeableSeat(*l.match, monster) : -1;
        // a big map refuses no player: one that can't play a running fight on the city's big version joins the world without a seat
        // and waits for the next fight (joinLobby), the next fight plays the city's stock version for it (startMatch), and a lobby of
        // its own plays the stock version
        if (l.world)
        {
            // the codes after ERROR are what the page tells apart: a full world and a fight that takes no one in yet
            int fighters = static_cast<int>(this->fighters(l).size());
            if (l.match)
                fighters = static_cast<int>(std::count_if(l.match->slots.begin(), l.match->slots.end(), [](const Slot &s) { return holdsPlace(s); })) +
                           static_cast<int>(l.worldQueuedJoiners.size()) + bigMapWaiters(l);   // the waiters of a big fight hold places too
            if (fighters >= seatsOf(l))
                return "ERROR world-full all " + std::to_string(seatsOf(l)) + " places in the world are taken";
            if (!(l.match && l.match->restartsOnJoin()))
            {
                if (l.match && l.match->parked && c.wire < proto::kWirePark)
                    return "ERROR world-busy the fight parks its free seats, which this page does not know; reload the page";
                if (l.match && l.match->clock.on && c.wire < proto::kWireClock)
                    return "ERROR world-busy the fight on runs on the server's clock, which this page does not know; reload the page";
                // one that can't play a fight on the city's big version waits for the next fight (joinLobby): it needs no seat now
                const bool waits = l.match && bigMapJoinFight(c, l, false, seat) != wotm::worldstages::BigMapPlay::plays;
                if (l.match && !waits && (!l.match->dropIn || c.wire < proto::kWireDropIn || takeableSeat(*l.match, 0) < 0))
                    return "ERROR world-busy a fight is on (" + std::to_string(fighters) + "/" + std::to_string(seatsOf(l)) +
                           ") and the seats a joiner can take are all held; try again soon";
            }
            if (!l.build.empty() && l.build != c.build)
                return "ERROR build differs from the world's (" + l.build + "); reload the page for the current wotlane";
            return {};
        }
        if (l.match)
            return "ERROR lobby is in a match; wait for it to end";
        if (static_cast<int>(seats) >= seatsOf(l))
            return "ERROR lobby is full";
        if (l.build != c.build)
            return "ERROR build differs from the lobby's (" + l.build + "); everyone needs the same wotlane";
        return {};
    }

    void Server::rejoinLobby(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const int li = lobbyByCode(w[1]);
        if (li < 0)
            return void(c.link->sendLine("ERROR the lobby is gone; host or join a new one"));
        if (c.lobby == li)
            return void(c.link->sendLine("ERROR you are already in this lobby"));
        finishMatchIfEveryoneGone(li);
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (!l.open)
            return void(c.link->sendLine("ERROR the lobby is gone; host or join a new one"));
        const std::string &token = w[2];
        // the place's old connection may still be open (a phone that switched networks reloads before the server sees the drop): it
        // gives the place up, as a ghost, and this connection takes it
        for (int m : l.members)
            if (!token.empty() && conns_[static_cast<size_t>(m)]->token == token)
            {
                dropMember(m);
                break;
            }
        auto g = std::find_if(l.ghosts.begin(), l.ghosts.end(), [&](const Lobby::Ghost &x) { return x.token == token; });
        if (token.empty() || g == l.ghosts.end())
            return void(c.link->sendLine("ERROR can't rejoin (that place is gone or was already used); join again with the code"));
        if (const std::string err = admitError(l, c, g->name, l.members.size(), g->pick.monster); !err.empty())
            return void(c.link->sendLine(err));
        std::string err;
        if (!monsterFits(l, g->pick, err))
            return void(c.link->sendLine("ERROR " + err));
        leaveLobby(ci);   // out of any other lobby first; this one keeps the ghost, so it stays open
        g = std::find_if(l.ghosts.begin(), l.ghosts.end(), [&](const Lobby::Ghost &x) { return x.token == token; });
        if (!l.open || g == l.ghosts.end())
            return void(c.link->sendLine("ERROR the lobby is gone; host or join a new one"));
        const Lobby::Ghost ghost = *g;
        l.ghosts.erase(g);   // a token is good once: the member gets a new one
        if (ghost.owner && l.host < 0)
            l.host = ci;
        log("lobby %s: %s is back", l.code.c_str(), ghost.name.c_str());
        addMember(ci, li, ghost.name, ghost.pick);
    }

    void Server::dropMember(int ci)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        // the world keeps no ghosts, and neither does a watcher (a ghost comes back as a player: a watcher watches again instead)
        if (c.lobby < 0 || !c.rejoin || c.token.empty() || lobbies_[static_cast<size_t>(c.lobby)].world || c.watcher)
            return leaveLobby(ci);
        const int li = c.lobby;
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        const bool owner = l.host == ci;
        l.ghosts.push_back({c.name, c.token, c.address, c.pick, owner, Clock::now() + std::chrono::milliseconds(cfg_.lingerMs)});
        stopVoice(ci);
        l.members.erase(std::remove(l.members.begin(), l.members.end(), ci), l.members.end());
        if (owner)
            l.host = -1;   // kept for the owner's REJOIN
        c.lobby = -1;
        c.token.clear();
        log("lobby %s: %s's page went away; their place is kept %d s", l.code.c_str(), c.name.c_str(), cfg_.lingerMs / 1000);
        diagEvent(l, "event=ghost player=" + c.name + " owner=" + (owner ? "1" : "0"));
        capLingering(li);
        if (!closeIfEmpty(li))
            sendMembers(li);
    }

    // a lobby left with only ghosts lingers only while fewer than maxLingering others do; past that its ghosts go and it closes
    void Server::capLingering(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (l.members.empty() && !l.ghosts.empty() && !l.match && lingeringLobbies() > cfg_.maxLingering)
        {
            log("lobby %s: too many lobbies waiting for a rematch; this one closes", l.code.c_str());
            l.ghosts.clear();
        }
    }

    void Server::expireGhosts()
    {
        const auto now = Clock::now();
        for (size_t li = 0; li < lobbies_.size(); ++li)
        {
            Lobby &l = lobbies_[li];
            if (!l.open || l.ghosts.empty())
                continue;
            bool any = false;
            for (const Lobby::Ghost &g : l.ghosts)
                if (g.until <= now)
                {
                    log("lobby %s: %s didn't come back", l.code.c_str(), g.name.c_str());
                    any = true;
                }
            if (!any)
                continue;
            l.ghosts.erase(std::remove_if(l.ghosts.begin(), l.ghosts.end(), [now](const Lobby::Ghost &g) { return g.until <= now; }), l.ghosts.end());
            const bool ownerAway = std::any_of(l.ghosts.begin(), l.ghosts.end(), [](const Lobby::Ghost &g) { return g.owner; });
            if (l.host < 0 && !ownerAway && !l.members.empty())
                l.host = l.members.front();   // the owner didn't come back: the lobby passes on, as when an owner leaves
            if (!closeIfEmpty(static_cast<int>(li)))
                sendMembers(static_cast<int>(li));
        }
    }

    int Server::lingeringLobbies() const
    {
        return static_cast<int>(std::count_if(lobbies_.begin(), lobbies_.end(), [](const Lobby &l) { return l.open && l.members.empty() && !l.ghosts.empty(); }));
    }

    std::string Server::newToken()
    {
        static std::random_device rd;   // unguessable: the token is the only thing a REJOIN shows
        static const char *const hex = "0123456789abcdef";
        std::string t;
        for (int i = 0; i < 4; ++i)
            for (uint32_t v = rd(), k = 0; k < 8; ++k, v >>= 4)
                t += hex[v & 15u];
        return t;
    }

    void Server::addMember(int ci, int li, const std::string &name, const proto::Pick &pick)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        l.members.push_back(ci);
        if (l.world && l.build.empty() && !c.watcher)   // the world adopts the first fighter's build until it empties (a watcher is checked, never pins it)
            l.build = c.build;
        const bool ownerAway = std::any_of(l.ghosts.begin(), l.ghosts.end(), [](const Lobby::Ghost &g) { return g.owner; });
        if (l.host < 0 && !ownerAway && !l.world && !c.watcher)   // an owner's ghost keeps the lobby until it rejoins or expires
            l.host = ci;
        c.lobby = li, c.name = name, c.pick = pick;
        c.link->sendLine("JOINED " + l.code);
        c.link->sendLine(settingsLine(l));
        log("lobby %s: %s joined (%s), %zu player(s)", l.code.c_str(), name.c_str(), c.watcher ? "watching" : ("monster " + pick.text()).c_str(),
            l.members.size());
        diagEvent(l, "event=join player=" + name + " transport=" + (dynamic_cast<WsLink *>(c.link.get()) ? "ws" : "tcp") +
                         " half_rate=" + (c.halfRate ? "1" : "0") + " country=" + (c.country.empty() ? "-" : c.country) +
                         " via=" + (c.path.empty() ? "-" : c.path) + (c.watcher ? " watcher=1" : "") +
                         " members=" + std::to_string(l.members.size()));
        sendMembers(li);
        if (l.world)
        {
            l.worldReturning.erase(name);
            if (auto vit = l.worldSavedVotes.find(name); vit != l.worldSavedVotes.end())
            {
                l.worldVote.cast(worldList_, l.stage, ci, vit->second);
                l.worldSavedVotes.erase(vit);
            }
            if (!l.worldCounting && !l.match && !c.watcher)   // a watcher starts no countdown: it waits for the fighters
            {
                l.diagFile = archive_.begin(l.code, "lobby");
                l.worldCounting = true;
                l.worldStartAt = Clock::now() + std::chrono::milliseconds(cfg_.worldStartWaitMs);
            }
            if (l.worldStarter < 0 && !l.worldRestarted && !l.match && !c.watcher)
                l.worldStarter = ci;
            sendWorld(li);
        }
        else if (c.rejoin)
        {
            c.token = newToken();
            c.link->sendLine("TOKEN " + c.token);   // REJOIN <code> <token> brings this member back after its page reloads
        }
    }

    long long Server::restartCooldownLeftMs(const Lobby &l, Clock::time_point now) const
    {
        if (cfg_.worldRestartCooldownMs <= 0 || l.worldLastRestart == Clock::time_point{})
            return 0;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - l.worldLastRestart).count();
        return std::max<long long>(0, cfg_.worldRestartCooldownMs - elapsed);
    }

    void Server::tickWorld()
    {
        const auto now = Clock::now();
        for (size_t li = 0; li < lobbies_.size(); ++li)
        {
            Lobby &l = lobbies_[li];
            if (!l.open || !l.world)
                continue;
            if (l.match)
            {
                if (l.match->restartsOnJoin() && !l.worldQueuedJoiners.empty())
                {
                    if (restartCooldownLeftMs(l, now) == 0)
                    {
                        const int first = l.worldQueuedJoiners.front();
                        const std::string who = first >= 0 && static_cast<size_t>(first) < conns_.size() && conns_[static_cast<size_t>(first)]
                                                    ? conns_[static_cast<size_t>(first)]->name
                                                    : "player";
                        restartWorldForJoin(static_cast<int>(li), who);
                    }
                    else if (now - l.worldLastLine >= std::chrono::seconds(1))
                        sendWorld(static_cast<int>(li));
                }
                continue;
            }
            const std::vector<int> seated = fighters(l);
            if (seated.empty())
            {
                // a bots choice other than the server's default (or a restart's lock) ends once nobody is seated past the grace
                if ((l.worldBotsOff != !cfg_.worldBots || l.worldRestarted) && now >= l.worldRestartGraceUntil)
                {
                    if (l.members.empty())
                        resetWorld(l);
                    else
                    {
                        l.worldBotsOff = !cfg_.worldBots;
                        l.worldRestarted = false;
                        l.worldStarter = -1;
                        l.worldReturning.clear();
                        l.worldSavedVotes.clear();
                        l.worldEndsAt = {};
                        l.worldVote.clear();
                        l.worldLastRestart = {};
                        l.worldRestartGraceUntil = {};
                        sendWorld(static_cast<int>(li));
                    }
                }
                continue;
            }
            if (!l.worldCounting)
                continue;
            const bool waitingForReturn = !l.worldReturning.empty() && now < l.worldRestartGraceUntil;
            if (static_cast<int>(seated.size()) >= cfg_.maxPlayers || (now >= l.worldStartAt && !waitingForReturn))
            {
                l.worldCounting = false;
                l.worldReturning.clear();
                l.worldSavedVotes.clear();
                if (l.worldRestarted && cfg_.worldRotateMs > 0 && l.worldEndsAt != Clock::time_point{} && now >= l.worldEndsAt)
                {
                    wotm::worldstages::Vote votes = l.worldVote;
                    votes.retain([&](int ci) { return std::find(l.members.begin(), l.members.end(), ci) != l.members.end(); });
                    l.stage = votes.winner(worldList_, l.stage);
                    l.worldEndsAt = {};
                    l.worldVote.clear();
                }
                startMatch(static_cast<int>(li));
                sendWorld(static_cast<int>(li));
            }
            else if (now - l.worldLastLine >= std::chrono::seconds(1))
                sendWorld(static_cast<int>(li));
        }
    }

    void Server::sendWorld(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (l.worldRotating)
            return;
        l.worldLastLine = Clock::now();
        std::string line = "WORLD " + l.code + (l.match ? " fighting" : " waiting");
        const int seats = l.match ? static_cast<int>(std::count_if(l.match->slots.begin(), l.match->slots.end(), [](const Slot &s) { return !s.gone; }))
                                  : static_cast<int>(fighters(l).size());
        line += " seats=" + std::to_string(seats) + "/" + std::to_string(seatsOf(l));
        if (cfg_.worldRotateMs > 0)
            line += " stage=" + l.stage;
        if (l.match && cfg_.worldRotateMs > 0)
        {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(l.worldEndsAt - l.worldLastLine).count();
            line += " ends_in=" + std::to_string(std::max<long long>(0, (left + 999) / 1000));
            if (voteOpen(l))
            {
                wotm::worldstages::Vote votes = l.worldVote;
                votes.retain([&](int ci) { return std::find(l.members.begin(), l.members.end(), ci) != l.members.end(); });
                std::string tally;
                for (const auto &[stage, n] : votes.tally(worldList_, l.stage))
                    if (stage != l.stage)
                        tally += (tally.empty() ? "" : ",") + stage + ":" + std::to_string(n);
                line += " vote=1 tally=" + tally + " next=" + votes.winner(worldList_, l.stage);
            }
        }
        if (!l.match && l.worldCounting)
        {
            const Clock::time_point deadline = !l.worldReturning.empty() && l.worldRestartGraceUntil > l.worldStartAt
                                                   ? std::max(l.worldStartAt, l.worldRestartGraceUntil)
                                                   : l.worldStartAt;
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - l.worldLastLine).count();
            line += " start_in=" + std::to_string(std::max<long long>(0, (left + 999) / 1000));
        }
        if ((l.match && l.match->botsOff) || (!l.match && l.worldBotsOff))
            line += " bots=0";
        if (!l.match && l.worldRestarted)
            line += " locked=1";
        if (l.match && l.match->restartsOnJoin() && !l.worldQueuedJoiners.empty())
            line += " restart_in=" + std::to_string((restartCooldownLeftMs(l, l.worldLastLine) + 999) / 1000);
        const std::string watching = " watching=" + std::to_string(watcherCount(l));   // level 5 clients also hear how many watch
        for (int m : l.members)   // a member waiting out a fight on the city's big version: its own lines say so
            if (const Conn &c = *conns_[static_cast<size_t>(m)]; c.wire >= 2)
                c.link->sendLine(line + (waitsBigMapFight(l, c) ? " wait=bigmap" : "") + (c.wire >= proto::kWireWatch ? watching : ""));
    }

    // the last worldVoteMs of a world fight that rotates
    bool Server::voteOpen(const Lobby &l) const
    {
        return l.world && l.match && !l.worldRotating && cfg_.worldRotateMs > 0 && cfg_.worldVoteMs > 0 && l.match->loneWait != Match::LoneWait::waited &&
               Clock::now() >= l.worldEndsAt - std::chrono::milliseconds(std::min(cfg_.worldVoteMs, cfg_.worldRotateMs));
    }

    // each poll: opens the vote (a WORLD line each second while it is open) and, when a world fight's time is up, rotates it
    void Server::tickWorldRotation()
    {
        const auto now = Clock::now();
        for (size_t li = 0; li < lobbies_.size(); ++li)
        {
            Lobby &l = lobbies_[li];
            if (!l.open || !l.world || !l.match || cfg_.worldRotateMs <= 0)
                continue;
            // its only human still loading: the fight's time is not taken from it (ServerConfig::loneLoadMs)
            if (l.match->loneWait != Match::LoneWait::waited)
                l.match->loneWaitTick = {};
            else if (l.worldEndsAt != Clock::time_point{})
            {
                if (l.match->loneWaitTick != Clock::time_point{})
                    l.worldEndsAt += now - l.match->loneWaitTick;
                l.match->loneWaitTick = now;
            }
            // a fight on a big-map city with no fighter whose game can play it left: it rotates now, not at its end (the 64 MB
            // players it refuses would wait for that)
            const std::vector<int> seated = fighters(l);
            const bool bigLeftAlone = !l.worldRotating && l.match->bigMap &&
                                      std::none_of(seated.begin(), seated.end(), [&](int m) {
                                          return bigMapHeldSeat(*conns_[static_cast<size_t>(m)], l, *l.match, -1) ==
                                                 wotm::worldstages::BigMapPlay::plays;
                                      });
            if (bigLeftAlone && now < l.worldEndsAt)
                log("lobby %s: no fighter left can play the big map on stage %s: the world rotates now", l.code.c_str(), l.stage.c_str());
            if (now >= l.worldEndsAt || bigLeftAlone)
                rotateWorld(static_cast<int>(li));
            else if (voteOpen(l) && now - l.worldLastLine >= std::chrono::seconds(1))
                sendWorld(static_cast<int>(li));
        }
    }

    // a world name did something: it is not idle
    void Server::noteWorldActive(const std::string &name)
    {
        worldNames_[name].activeAt = Clock::now();
    }

    // input a world seat sent: real input is play (the name is active, and the copy VM is wanted)
    void Server::notePlay(const Match &m, const Slot &s, const std::vector<PadState> &states)
    {
        if (!lobbies_[static_cast<size_t>(m.lobby)].world || std::none_of(states.begin(), states.end(), realInput))
            return;
        noteWorldActive(s.name);
        worldPlayedAt_ = Clock::now();
    }

    // each poll: a name that joins the world for the first time (or after kWorldNameForget away) starts active; a member or watcher
    // that did nothing for worldIdleMs is taken out (IDLE <code> <minutes>), unless it is in the fight (playing
    // or receiving it as a watcher, while it loads or runs): watching is presence, and only the play keeps the copy VM up
    void Server::tickWorldIdle()
    {
        if (!cfg_.world || lobbies_.empty())
            return;
        const Clock::time_point now = Clock::now();
        Lobby &l = lobbies_.front();
        for (int ci : l.members)
            worldNames_.try_emplace(conns_[static_cast<size_t>(ci)]->name, WorldName{now, {}});
        for (auto it = worldNames_.begin(); it != worldNames_.end();)
        {
            if (memberNamed(l, it->first) >= 0 || nameInMatch(l, it->first, false) || nameInMatch(l, it->first, true))
                it->second.goneSince = {};
            else if (it->second.goneSince == Clock::time_point{})
                it->second.goneSince = now;
            else if (now - it->second.goneSince >= kWorldNameForget)
            {
                it = worldNames_.erase(it);
                continue;
            }
            ++it;
        }
        if (cfg_.worldIdleMs <= 0)
            return;
        const std::vector<int> members = l.members;
        for (int ci : members)
        {
            Conn &c = *conns_[static_cast<size_t>(ci)];
            const auto it = worldNames_.find(c.name);
            if (nameInMatch(l, c.name, c.watcher) || it == worldNames_.end() ||
                now - it->second.activeAt < std::chrono::milliseconds(cfg_.worldIdleMs))
                continue;
            const int minutes = (cfg_.worldIdleMs + 59999) / 60000;
            log("lobby %s: %s did nothing for %d min and is taken out", l.code.c_str(), c.name.c_str(), minutes);
            diagEvent(l, "event=world_idle player=" + c.name + (c.watcher ? " watcher=1" : ""));
            worldNames_.erase(it);
            c.link->sendLine("IDLE " + l.code + " " + std::to_string(minutes));
            leaveLobby(ci);
        }
    }

    // the fight is over: the stage is the vote's winner (the rotation's next with no votes), everyone is told and taken out of the match,
    // and the world, empty, starts over on that stage; the pages come back by themselves
    void Server::rotateWorld(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        wotm::worldstages::Vote votes = l.worldVote;
        votes.retain([&](int ci) { return std::find(l.members.begin(), l.members.end(), ci) != l.members.end(); });
        const std::string next = votes.winner(worldList_, l.stage);
        const std::string line = "WORLD " + l.code + " rotating stage=" + l.stage + " next=" + next;
        for (int m : l.members)
            if (conns_[static_cast<size_t>(m)]->wire >= 2)
                conns_[static_cast<size_t>(m)]->link->sendLine(line);
        log("lobby %s: the fight on stage %s is over; the world moves to stage %s", l.code.c_str(), l.stage.c_str(), next.c_str());
        diagEvent(l, "event=world_rotate stage=" + l.stage + " next=" + next);
        l.stage = next;
        l.worldRotating = true;   // from here the members only hear that it is over (the line above) and LEFT
        Match &m = *l.match;
        const bool botsOff = m.botsOff;
        std::set<std::string> returning;
        for (const Slot &s : m.slots)
            if (!s.gone)
                returning.insert(s.name);
        for (size_t si = 0; si < m.slots.size(); ++si)
        {
            Slot &s = m.slots[si];
            if (s.gone)
                continue;
            if (s.peer)
            {
                dataOf(s.peer) = nullptr;
                refuse(s.peer, "world-rotating next=" + next + " the world moves to the next city");
            }
            dropSlot(m, static_cast<int>(si), false);
        }
        dropWatchers(m, "world-rotating next=" + next + " the world moves to the next city");   // their pages come back as watchers
        // a member with no slot in the match (one still on its way into the fight) is taken out too: the world must always get to an empty
        // lobby, or it waits for a join or a leave that nobody is going to make
        const std::vector<int> rest = l.members;
        for (int ci : rest)
        {
            conns_[static_cast<size_t>(ci)]->link->sendLine("LEFT " + l.code);
            leaveLobby(ci);
        }
        finishMatchIfEveryoneGone(li);
        if (botsOff)   // the fighters who turned bots off keep them off on the next city if they come back within the grace
        {
            l.worldRotating = false;
            l.worldBotsOff = true;
            l.worldRestarted = true;
            l.worldStarter = -1;
            l.worldRestartGraceUntil = Clock::now() + std::chrono::milliseconds(std::max(cfg_.worldStartWaitMs, cfg_.worldRestartGraceMs));
            l.worldReturning = std::move(returning);
        }
        else if (!cfg_.worldBots)   // bots the starter enabled stay on for the fighters who come back within the grace (not locked)
        {
            l.worldRotating = false;
            l.worldBotsOff = false;
            l.worldStarter = -1;
            l.worldRestartGraceUntil = Clock::now() + std::chrono::milliseconds(std::max(cfg_.worldStartWaitMs, cfg_.worldRestartGraceMs));
            l.worldReturning = std::move(returning);
        }
    }

    // a friend joined a running bots-off fight: end the fight on the same city (same reload/auto-rejoin path as rotateWorld), preserve
    // the rotation deadline, votes, bots-off lock and any joiners queued during cooldown, and hold start for returning fighters
    void Server::restartWorldForJoin(int li, const std::string &joinerName)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        const std::string stage = l.stage;
        const Clock::time_point now = Clock::now();
        const Clock::time_point savedEndsAt = l.worldEndsAt;
        const std::vector<int> queued = l.worldQueuedJoiners;
        auto isQueued = [&](int ci) { return std::find(queued.begin(), queued.end(), ci) != queued.end(); };
        std::set<std::string> returning;
        std::map<std::string, std::string> savedVotes = l.worldSavedVotes;
        Match &m = *l.match;
        for (const Slot &s : m.slots)
            if (!s.gone)
                returning.insert(s.name);
        for (int ci : l.members)
            if (!isQueued(ci) && conns_[static_cast<size_t>(ci)])
                if (const std::string v = l.worldVote.choiceOf(ci); !v.empty())
                    savedVotes[conns_[static_cast<size_t>(ci)]->name] = v;

        const std::string line = "WORLD " + l.code + " rotating stage=" + stage + " next=" + stage + " joiner=" + joinerName;
        for (int ci : l.members)
            if (!isQueued(ci) && conns_[static_cast<size_t>(ci)]->wire >= 2)
                conns_[static_cast<size_t>(ci)]->link->sendLine(line);
        log("lobby %s: %s joined a bots-off fight on stage %s; restarting the fight", l.code.c_str(), joinerName.c_str(), stage.c_str());
        diagEvent(l, "event=world_restart stage=" + stage + " joiner=" + joinerName);
        l.worldRotating = true;
        const std::string reason = "world-rotating next=" + stage + " joiner=" + joinerName + " " + joinerName + " joined; restarting the fight";
        for (size_t si = 0; si < m.slots.size(); ++si)
        {
            Slot &s = m.slots[si];
            if (s.gone)
                continue;
            if (s.peer)
            {
                dataOf(s.peer) = nullptr;
                refuse(s.peer, reason);
            }
            dropSlot(m, static_cast<int>(si), false);
        }
        dropWatchers(m, reason);
        const std::vector<int> rest = l.members;
        for (int ci : rest)
        {
            if (isQueued(ci))
                continue;
            conns_[static_cast<size_t>(ci)]->link->sendLine("LEFT " + l.code);
            leaveLobby(ci);
        }
        l.worldQueuedJoiners.clear();
        finishMatchIfEveryoneGone(li);
        l.worldRotating = false;
        l.worldBotsOff = true;
        l.worldRestarted = true;
        l.worldStarter = -1;
        l.worldLastRestart = now;
        const int graceMs = std::max(cfg_.worldStartWaitMs, cfg_.worldRestartGraceMs);
        l.worldRestartGraceUntil = now + std::chrono::milliseconds(graceMs);
        l.worldReturning = std::move(returning);
        l.worldEndsAt = savedEndsAt;
        l.worldSavedVotes = std::move(savedVotes);
        if (!fighters(l).empty())   // queued joiners are still in the lobby: start their restart countdown now
        {
            l.diagFile = archive_.begin(l.code, "lobby");
            l.worldCounting = true;
            l.worldStartAt = now + std::chrono::milliseconds(cfg_.worldStartWaitMs);
            sendMembers(li);
            sendWorld(li);
        }
    }

    // VOTE <stage>: a world member's choice of the next city while the vote is open; voting again moves the vote
    void Server::castVote(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0 || !lobbies_[static_cast<size_t>(c.lobby)].world)
            return void(c.link->sendLine("ERROR join the world first: the vote is its"));
        if (c.watcher)
            return void(c.link->sendLine("ERROR watchers don't vote: the vote is the fighters'"));
        Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        if (w.size() < 2 || !voteOpen(l))
            return void(c.link->sendLine("ERROR no vote is open (it opens for the last " + std::to_string(cfg_.worldVoteMs / 1000) + " s of a fight)"));
        if (!l.worldVote.cast(worldList_, l.stage, ci, w[1]))
            return void(c.link->sendLine("ERROR that city is not a choice (the cities are " + cfg_.worldStages + "; the fight's own city can't follow itself)"));
        sendWorld(c.lobby);
    }

    void Server::leaveWorldMember(int li, const std::string &name, bool watcher)
    {
        const Lobby &l = lobbies_[static_cast<size_t>(li)];
        const int ci = memberNamed(l, name);
        if (ci < 0 || conns_[static_cast<size_t>(ci)]->watcher != watcher)
            return;
        const std::string code = l.code;
        conns_[static_cast<size_t>(ci)]->link->sendLine("LEFT " + code);
        leaveLobby(ci);
    }

    // SET [stage=<stage number or map id>] [wins=<wins>] [mods=<list>]: owner only; an unknown modifier or a bad stage changes nothing
    void Server::setLobby(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return void(c.link->sendLine("ERROR join a lobby first"));
        Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        if (l.world)
        {
            const std::map<std::string, std::string> kv = proto::keyValues(w);
            if (kv.size() != 1 || (!kv.count("bots") && !kv.count("start")))
                return void(c.link->sendLine("ERROR the world's stage, wins and modifiers are fixed"));
            if (l.match || !l.worldCounting)
                return void(c.link->sendLine("ERROR the world fight has already started"));
            if (l.worldStarter != ci)
                return void(c.link->sendLine("ERROR only the player who started the countdown can turn bots on or off or start now"));
            if (kv.count("start"))   // Start now: the countdown ends at once (the next tick starts the fight; later players drop in)
            {
                if (kv.at("start") != "1")
                    return void(c.link->sendLine("ERROR start= takes 1 (start the world fight now)"));
                l.worldStartAt = Clock::now();
                log("lobby %s: %s starts the fight now", l.code.c_str(), c.name.c_str());
                diagEvent(l, "event=world_start_now player=" + c.name);
                sendSettings(c.lobby);
                sendWorld(c.lobby);
                return;
            }
            const std::string &v = kv.at("bots");
            if (v != "0" && v != "1")
                return void(c.link->sendLine("ERROR bots= takes 0 (off) or 1 (on)"));
            const bool off = v == "0";
            if (off != l.worldBotsOff)
            {
                l.worldBotsOff = off;
                log("lobby %s: %s turned bots %s", l.code.c_str(), c.name.c_str(), off ? "off" : "on");
                diagEvent(l, "event=world_bots player=" + c.name + " bots=" + (off ? "0" : "1"));
            }
            sendSettings(c.lobby);
            sendWorld(c.lobby);
            return;
        }
        if (l.host != ci)
            return void(c.link->sendLine("ERROR only the lobby owner can change the stage, wins and modifiers"));
        const std::map<std::string, std::string> kv = proto::keyValues(w);
        int mods = 0;
        if (auto it = kv.find("mods"); it != kv.end() && !wotm::modifiers::parse(it->second, mods))
            return void(c.link->sendLine("ERROR unknown modifier in \"" + it->second + "\" (known: jump, fast, turbo, glass, grow, kills)"));
        if (auto it = kv.find("voice"); it != kv.end() && it->second != "0" && it->second != "1")
            return void(c.link->sendLine("ERROR voice= takes 0 (off for the lobby) or 1 (on)"));
        if (auto it = kv.find("stage"); it != kv.end() && !proto::validStage(it->second))
            return void(c.link->sendLine("ERROR bad stage \"" + it->second + "\" (a stage number, or a saved map's id: a letter, then a-z, 0-9 "
                                         "and _, up to 16)"));
        if (auto it = kv.find("stage"); it != kv.end())
            for (int m : l.members)   // every member must play the next fight there: a big map only on 128 MB games (a phone on no stream)
            {
                const Conn &mc = *conns_[static_cast<size_t>(m)];
                if (const std::string refused = bigMapRefusalFor(mc, l, it->second, bigMapNextFight(mc, l, it->second, mc.watcher)); !refused.empty())
                    return void(c.link->sendLine(refused));
            }
        if (kv.count("mods"))
            l.mods = wotm::modifiers::format(mods);
        if (auto it = kv.find("stage"); it != kv.end())
            l.stage = it->second;
        if (auto it = kv.find("wins"); it != kv.end())
            l.wins = std::clamp(std::atoi(it->second.c_str()), 0, proto::kMaxWins);
        if (auto it = kv.find("watch"); it != kv.end())   // watch=0: no WATCH is taken from here on (the watchers already in stay)
            l.watch = it->second != "0";
        if (auto it = kv.find("voice"); it != kv.end() && (it->second == "0") != l.voiceOff)
        {
            l.voiceOff = it->second == "0";
            if (l.voiceOff)   // everyone in voice leaves it; SETTINGS tells their pages why
                for (int m : l.members)
                    stopVoice(m);
            log("lobby %s: voice %s", l.code.c_str(), l.voiceOff ? "off" : "on");
        }
        sendSettings(c.lobby);
    }

    // MONSTER <monster>[:<skin>]: any member, while the lobby waits; the same checks as JOIN, against the other members (#14)
    void Server::changeMonster(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return void(c.link->sendLine("ERROR join a lobby first"));
        const Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        if (l.match)
            return void(c.link->sendLine("ERROR lobby is in a match; change monster after it ends"));
        if (c.watcher)
            return void(c.link->sendLine("ERROR a watcher plays no monster; join to play"));
        proto::Pick pick;
        if (!proto::parsePick(w[1], pick))
            return void(c.link->sendLine(kBadPick));
        std::string err;
        if (!monsterFits(l, pick, err, ci))
            return void(c.link->sendLine("ERROR " + err));
        c.pick = pick;
        log("lobby %s: %s changed monster to %s", l.code.c_str(), c.name.c_str(), pick.text().c_str());
        sendMembers(c.lobby);
    }

    bool Server::nameInMatch(const Lobby &l, const std::string &name, bool watchers) const
    {
        if (!l.match)
            return false;
        for (const Slot &s : watchers ? l.match->watchers : l.match->slots)
            if (!s.gone && !s.bot && s.name == name)
                return true;
        return false;
    }

    int Server::memberNamed(const Lobby &l, const std::string &name) const
    {
        for (int m : l.members)
            if (conns_[static_cast<size_t>(m)]->name == name)
                return m;
        return -1;
    }

    Server::Lobby *Server::ownedWaitingLobby(int ci, const char *notOwner)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return c.link->sendLine("ERROR join a lobby first"), nullptr;
        Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        if (l.host != ci)
            return c.link->sendLine(std::string("ERROR ") + notOwner), nullptr;
        if (l.match)
            return c.link->sendLine("ERROR the match has started"), nullptr;
        return &l;
    }

    // KICK <name>: the member gets KICKED <code> <seconds of ban>, leaves the lobby (the others get MEMBERS) and keeps its connection
    void Server::kickMember(int ci, const std::string &name)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        Lobby *l = ownedWaitingLobby(ci, "only the lobby owner can remove a member");
        if (!l)
            return;
        const int target = memberNamed(*l, name);
        if (target == ci)
            return void(c.link->sendLine("ERROR you can't remove yourself; leave instead"));
        const auto now = Clock::now();
        const auto ghost = std::find_if(l->ghosts.begin(), l->ghosts.end(), [&](const Lobby::Ghost &g) { return g.name == name; });
        if (target < 0 && ghost != l->ghosts.end())
        {
            // a member whose page is reloading: its place and token go, and it can't join again for the ban, as a live member
            l->bans.push_back({name, ghost->address, now + std::chrono::milliseconds(cfg_.kickBanMs)});
            l->ghosts.erase(ghost);
            log("lobby %s: %s removed %s (away)", l->code.c_str(), c.name.c_str(), name.c_str());
            diagEvent(*l, "event=kick owner=" + c.name + " player=" + name);
            return;
        }
        if (target < 0)
            return void(c.link->sendLine("ERROR " + name + " is not in this lobby"));
        l->bans.erase(std::remove_if(l->bans.begin(), l->bans.end(), [now](const Lobby::Ban &b) { return b.until <= now; }), l->bans.end());
        l->bans.push_back({name, conns_[static_cast<size_t>(target)]->address, now + std::chrono::milliseconds(cfg_.kickBanMs)});
        log("lobby %s: %s removed %s", l->code.c_str(), c.name.c_str(), name.c_str());
        diagEvent(*l, "event=kick owner=" + c.name + " player=" + name);
        conns_[static_cast<size_t>(target)]->link->sendLine("KICKED " + l->code + " " + std::to_string((cfg_.kickBanMs + 999) / 1000));
        leaveLobby(target);
    }

    // OWNER <name>: the lobby's settings and START go to that member; MEMBERS tells everyone
    void Server::handOver(int ci, const std::string &name)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        Lobby *l = ownedWaitingLobby(ci, "only the lobby owner can hand the lobby to someone else");
        if (!l)
            return;
        const int target = memberNamed(*l, name);
        if (target == ci)
            return void(c.link->sendLine("ERROR you are the owner already"));
        if (target < 0)
            return void(c.link->sendLine("ERROR " + name + " is not in this lobby"));
        if (conns_[static_cast<size_t>(target)]->watcher)
            return void(c.link->sendLine("ERROR " + name + " only watches; the owner must play"));
        l->host = target;
        log("lobby %s: %s handed the lobby to %s", l->code.c_str(), c.name.c_str(), name.c_str());
        diagEvent(*l, "event=owner from=" + c.name + " to=" + name);
        sendMembers(c.lobby);
    }

    void Server::setHealth(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return void(c.link->sendLine("ERROR join a lobby first"));
        const auto number = [&w](size_t i, double max, double &out) {
            if (i >= w.size())
                return false;
            char *end = nullptr;
            out = std::strtod(w[i].c_str(), &end);
            return *end == 0 && std::isfinite(out) && out >= 0 && out <= max;
        };
        // "HEALTH sw" alone: drawing in software, not measured yet; else the numbers and an optional "sw"
        if (w.size() == 2 && w[1] == "sw")
            return void(c.softwareGl = true);
        double fps = 0, workMs = 0, hz = 0;
        const bool sw = w.size() == 5 && w[4] == "sw";
        if ((w.size() != 4 && !sw) || !number(1, 1000, fps) || !number(2, 1000, workMs) || !number(3, 240, hz) || hz < 1 || hz != std::floor(hz))
            return void(c.link->sendLine("ERROR HEALTH <own fps> <work ms> <hz>: numbers in range"));
        c.hasHealth = true, c.healthFps = fps, c.healthWorkMs = workMs, c.healthHz = static_cast<int>(hz);
        c.softwareGl = sw;
    }

    void Server::leaveLobby(int ci)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return;
        Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        const int li = c.lobby;
        if (l.world && l.match)   // a joiner that leaves before its seat is its own gives the seat back to the bot
            for (Slot &s : l.match->slots)
                if (s.joiner && s.bot && s.name == c.name)
                {
                    if (s.peer)   // its match connection, reached or catching up, goes too
                    {
                        refuse(s.peer, "you left the world before your seat was yours");
                        s.peer = {};
                    }
                    s.gone = true;
                    releaseSeat(*l.match, s);
                }
        // a watcher's match connection lives on without its lobby connection, as a seat's does (tools/net_lobby.py closes the lobby
        // once the MATCH line came): its watching ends with the match connection
        stopVoice(ci);
        l.members.erase(std::remove(l.members.begin(), l.members.end(), ci), l.members.end());
        if (l.world)
        {
            l.worldVote.drop(ci);   // the next connection to take this index must not inherit the vote
            l.worldQueuedJoiners.erase(std::remove(l.worldQueuedJoiners.begin(), l.worldQueuedJoiners.end(), ci), l.worldQueuedJoiners.end());
        }
        c.lobby = -1;
        c.token.clear();   // leaving on purpose gives the rejoin up
        c.hasHealth = false;
        c.softwareGl = false;
        c.watcher = false;
        if (l.host == ci)
        {
            const std::vector<int> rest = fighters(l);   // a watcher never owns the lobby
            l.host = rest.empty() ? -1 : rest.front();
        }
        if (l.world && !l.match)
        {
            const std::vector<int> rest = fighters(l);
            if (rest.empty())
            {
                l.worldStarter = -1;
                if (l.worldRestarted && Clock::now() < l.worldRestartGraceUntil)
                    l.worldCounting = false;   // grace holds bots-off for returning fighters; they start a fresh countdown on return
                else
                {
                    l.worldBotsOff = !cfg_.worldBots;
                    l.worldRestarted = false;
                }
            }
            else if (l.worldStarter == ci)
                l.worldStarter = rest.front();
        }
        log("lobby %s: %s left", l.code.c_str(), c.name.c_str());
        capLingering(li);
        if (!closeIfEmpty(li))
        {
            sendMembers(li);
            if (l.world)
                sendWorld(li);
        }
    }

    // a lobby with no members and no match closes (drops off the list and frees the slot); returns whether it closed
    bool Server::closeIfEmpty(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (!l.open || l.match)
            return false;
        if (!l.world && !l.members.empty() && l.ghosts.empty() && fighters(l).empty())
        {
            // only watchers left in a private lobby, with nobody coming back: nothing to watch, so they leave and the lobby closes
            const std::vector<int> rest = l.members;
            for (int ci : rest)
            {
                conns_[static_cast<size_t>(ci)]->link->sendLine("LEFT " + l.code);
                leaveLobby(ci);   // the last one closes the lobby through this very function
            }
            return !l.open;
        }
        if (!l.members.empty() || !l.ghosts.empty())
            return false;
        if (l.world)   // never closes: it starts over (unless a restart grace window holds bots-off for returning fighters)
        {
            if (l.worldRestarted && Clock::now() < l.worldRestartGraceUntil)
                return false;
            resetWorld(l);
            return false;
        }
        log("lobby %s: empty, closed", l.code.c_str());
        l.open = false;
        l.code.clear(), l.name.clear(), l.password.clear(), l.build.clear(), l.diagFile.clear();
        l.bans.clear();
        l.ghosts.clear();
        l.voiceOff = false;
        l.host = -1;
        return true;
    }

    void Server::sendMembers(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        std::vector<std::string> v, watching;
        for (int m : l.members)
            if (const Conn &c = *conns_[static_cast<size_t>(m)]; c.watcher)
                watching.push_back(c.name);
            else
                v.push_back(c.name + ":" + c.pick.text());
        const std::string host = l.host >= 0 ? conns_[static_cast<size_t>(l.host)]->name : "-";
        const std::string line = "MEMBERS " + l.code + " " + host + " " + (v.empty() ? "-" : join(v, ","));
        // the watchers are listed apart, to level 5 clients only: an older page or launcher would show them as players
        const std::string tail = watching.empty() ? "" : " watching=" + join(watching, ",");
        for (int m : l.members)
            if (const Conn &c = *conns_[static_cast<size_t>(m)]; c.wire >= proto::kWireWatch)
                c.link->sendLine(line + tail);
            else
                c.link->sendLine(line);
    }

    void Server::tickLobbyPings()
    {
        const auto now = Clock::now();
        for (Lobby &l : lobbies_)
        {
            if (!l.open || l.match || l.members.empty() || now - l.lastPings < std::chrono::seconds(1))
                continue;
            l.lastPings = now;
            std::vector<std::string> v;
            for (int m : l.members)
            {
                Conn &c = *conns_[static_cast<size_t>(m)];
                c.link->ping();
                const int ms = c.link->pingMs();
                v.push_back(c.name + ":" + (ms < 0 ? "-" : std::to_string(ms)));
            }
            const std::string line = "PINGS " + l.code + " " + join(v, ",");
            for (int m : l.members)
                conns_[static_cast<size_t>(m)]->link->sendLine(line);
            v.clear();
            for (int m : l.members)
            {
                const Conn &c = *conns_[static_cast<size_t>(m)];
                char buf[64] = ":-:-:-";
                if (c.hasHealth)
                    std::snprintf(buf, sizeof buf, ":%.1f:%.1f:%d", c.healthFps, c.healthWorkMs, c.healthHz);
                if (c.hasHealth || c.softwareGl)
                    v.push_back(c.name + buf + (c.softwareGl ? ":sw" : ""));
            }
            if (!v.empty())
                for (int m : l.members)
                    conns_[static_cast<size_t>(m)]->link->sendLine("HEALTH " + l.code + " " + join(v, ","));
        }
    }

    void Server::chat(int ci, const std::string &line)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return void(c.link->sendLine("ERROR join a lobby first"));
        Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        if (l.match)
            return void(c.link->sendLine("ERROR chat is only open before the match"));
        // printable text only: control characters go, the ends are trimmed, and the cut never splits a UTF-8 character
        std::string text;
        for (size_t i = 4; i < line.size(); ++i)
            if (static_cast<unsigned char>(line[i]) >= 0x20 && static_cast<unsigned char>(line[i]) != 0x7f)
                text += line[i];
        if (!proto::validUtf8(text))
            return void(c.link->sendLine("ERROR chat text is not valid text"));
        const auto trim = [&text] {
            const size_t first = text.find_first_not_of(' '), last = text.find_last_not_of(' ');
            text = first == std::string::npos ? "" : text.substr(first, last - first + 1);
        };
        trim();
        if (text.size() > proto::kMaxChatBytes)
        {
            size_t cut = proto::kMaxChatBytes;
            while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
                --cut;
            text.resize(cut);
            trim();
        }
        if (text.empty())
            return;
        const auto now = Clock::now();
        if (now - c.chatWindow >= std::chrono::milliseconds(proto::kChatWindowMs))
        {
            c.chatWindow = now;
            c.chatLines = 0;
        }
        if (++c.chatLines > proto::kChatBurst)
            return void(c.link->sendLine("ERROR chat too fast; wait a few seconds"));
        const std::string out = "CHAT " + l.code + " " + c.name + " " + text;
        for (int m : l.members)
            conns_[static_cast<size_t>(m)]->link->sendLine(out);
    }

    // ---- voice chat signaling ----

    void Server::voiceLine(int ci, const std::vector<std::string> &w)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.lobby < 0)
            return void(c.link->sendLine("ERROR voice: join a lobby first"));
        Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        if (c.watcher)   // a watcher never reaches the players (and holds no voice, so off and to have nothing to do)
            return void(c.link->sendLine("ERROR voice: a watcher does not talk to the players; join to play"));
        // every VOICE line counts: on and off reach everyone in voice and on mints a relay credential
        if (!c.voiceSignals.take(Clock::now()))
            return void(c.link->sendLine("ERROR voice: signaling too fast"));
        const std::string sub = w.size() >= 2 ? w[1] : "";
        if (sub == "on")
        {
            if (l.voiceOff)
                return void(c.link->sendLine("ERROR voice is off in this lobby"));
            if (cfg_.turnSecret.empty() || cfg_.turnUrls.empty())   // relay only: without a relay, voice would show the players' addresses
                return void(c.link->sendLine("ERROR voice is not available on this server"));
            if (!takeVoiceMint(ci))
                return void(c.link->sendLine("ERROR voice: too many voice credentials, try again later"));
            const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            // the id is random, so the relay's own logs never hold a player's name
            const voice::TurnCredential cred = voice::turnCredential(cfg_.turnSecret, now + cfg_.turnTtlS, newToken().substr(0, 12));
            c.link->sendLine("VOICE " + l.code + " turn " + std::to_string(cfg_.turnTtlS) + " " + cred.user + " " + cred.password + " " + cfg_.turnUrls);
            return grantVoice(ci);
        }
        if (sub == "off")
            return stopVoice(ci);
        if (sub != "to" || w.size() != 5)
            return void(c.link->sendLine("ERROR VOICE on | off | to <name> <kind> <payload>"));
        if (!c.voice)
            return void(c.link->sendLine("ERROR voice: turn voice on first"));
        if (!voice::validKind(w[3]))
            return void(c.link->sendLine("ERROR voice: unknown signal"));
        if (!voice::validPayload(w[4]))
            return void(c.link->sendLine("ERROR voice: signal too long or not base64"));
        const int target = memberNamed(l, w[2]);
        if (target < 0 || target == ci || !conns_[static_cast<size_t>(target)]->voice)   // gone, or never in voice: the sender drops its link
            return void(c.link->sendLine("VOICE " + l.code + " off " + w[2]));
        conns_[static_cast<size_t>(target)]->link->sendLine("VOICE " + l.code + " from " + c.name + " " + w[3] + " " + w[4]);
    }

    bool Server::takeVoiceMint(int ci)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const auto now = Clock::now();
        const auto window = std::chrono::seconds(cfg_.turnTtlS);
        const auto old = [&](Clock::time_point t) { return now - t >= window; };
        c.voiceMintTimes.erase(std::remove_if(c.voiceMintTimes.begin(), c.voiceMintTimes.end(), old), c.voiceMintTimes.end());
        for (auto it = voiceMints_.begin(); it != voiceMints_.end();)   // addresses with none left in the window go
        {
            it->second.erase(std::remove_if(it->second.begin(), it->second.end(), old), it->second.end());
            it = it->second.empty() ? voiceMints_.erase(it) : std::next(it);
        }
        std::vector<Clock::time_point> &here = voiceMints_[voice::addressKey(c.address)];
        if (static_cast<int>(c.voiceMintTimes.size()) >= cfg_.voiceMintsPerConnection || static_cast<int>(here.size()) >= cfg_.voiceMintsPerAddress)
        {
            if (here.empty())
                voiceMints_.erase(voice::addressKey(c.address));
            return false;
        }
        c.voiceMintTimes.push_back(now);
        here.push_back(now);
        return true;
    }

    // the member is in voice from now (once it has its credential): it hears who else is, and they hear of it
    void Server::grantVoice(int ci)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (c.voice || c.lobby < 0)
            return;   // a renewed credential: nothing changes for the others
        c.voice = true;
        const Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        for (int m : l.members)
        {
            Conn &o = *conns_[static_cast<size_t>(m)];
            if (m == ci || !o.voice)
                continue;
            c.link->sendLine("VOICE " + l.code + " on " + o.name);
            o.link->sendLine("VOICE " + l.code + " on " + c.name);
        }
    }

    void Server::stopVoice(int ci)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (!c.voice)
            return;
        c.voice = false;
        if (c.lobby < 0)
            return;
        const Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
        for (int m : l.members)
            if (m != ci && conns_[static_cast<size_t>(m)]->voice)
                conns_[static_cast<size_t>(m)]->link->sendLine("VOICE " + l.code + " off " + c.name);
    }

    // ---- diagnostics ----

    void Server::diagLine(const std::string &file, const std::string &line, bool fromServer)
    {
        if (cfg_.log)
        {
            std::printf("[diag] %s\n", line.c_str());
            std::fflush(stdout);
        }
        if (cfg_.logSink)
            cfg_.logSink("[diag] " + line);
        archive_.append(file, diag::utcNow() + " " + line, fromServer);
    }

    void Server::diagEvent(const Lobby &l, const std::string &text)
    {
        diagLine(l.diagFile, "src=server lobby=" + l.code + " " + text);
    }

    // The player and lobby come from the connection when it is in a lobby (src=client). A page back on its front panel after a match has
    // no lobby connection, so its report says which lobby and who it was; nothing proves that, so such a report goes to the day's
    // reports file as a claim (src=client_outside claimed_lobby= claimed_player=) and never into a lobby's own file. The keys the
    // server's own lines use can't be repeated by a report
    void Server::diagReport(int ci, const std::string &line)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        const auto now = Clock::now();
        if (now - c.diagWindow >= std::chrono::milliseconds(proto::kDiagWindowMs))
        {
            c.diagWindow = now;
            c.diagLines = 0;
        }
        if (++c.diagLines > proto::kDiagBurst)
            return;
        diag::Report r;
        if (!diag::parse(proto::words(line), r))
            return;
        const std::string claimedLobby = r.get("lobby"), claimedName = r.get("name");
        static const char *const kServerKeys[] = {"src", "lobby", "name", "player", "event", "slot", "transport", "claimed_lobby", "claimed_player"};
        r.fields.erase(std::remove_if(r.fields.begin(), r.fields.end(),
                                      [](const auto &f) { return std::find(std::begin(kServerKeys), std::end(kServerKeys), f.first) != std::end(kServerKeys); }),
                       r.fields.end());
        if (c.lobby >= 0)
        {
            const Lobby &l = lobbies_[static_cast<size_t>(c.lobby)];
            if (l.match && l.match->started)
                for (Slot &s : l.match->slots)
                    if (s.name == c.name)
                        s.stats.addReport(r);
            diagLine(l.diagFile, "src=client lobby=" + l.code + " player=" + c.name + " " + diag::format(r), false);
            return;
        }
        const std::string code = validLobbyCode(claimedLobby) ? claimedLobby : "-";
        const std::string name = proto::cleanName(claimedName).empty() ? "-" : proto::cleanName(claimedName);
        diagLine(archive_.reportsFile(), "src=client_outside claimed_lobby=" + code + " claimed_player=" + name + " " + diag::format(r), false);
    }

    uint32_t Server::reach(const Match &m, size_t slot)
    {
        const Slot &s = m.slots[slot];
        if (m.clock.on)   // the sealed frames are every seat's alike: the member's own frontier is its proposals, its delay ahead of its game
        {
            const uint32_t next = m.clock.proposals[slot].next();
            return next > s.advised ? next - s.advised : 0u;
        }
        return m.inputs.nextMissing(static_cast<int>(slot)) + (s.path > s.advised ? s.path - s.advised : 0u);
    }

    // For each player of a started match, every 100 ms: how many frames their inputs are behind the player furthest ahead. A player
    // whose inputs arrive late holds everyone else's frames back by this much
    void Server::sampleBehind(Match &m)
    {
        const Clock::time_point now = Clock::now();
        if (now - m.lastBehind < std::chrono::milliseconds(100))
            return;
        m.lastBehind = now;
        uint32_t lead = 0;
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (!m.slots[i].gone && !m.slots[i].bot)   // a joiner catching up plays no seat yet
                lead = std::max(lead, reach(m, i));
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            Slot &s = m.slots[i];
            if (s.gone || !s.peer || s.bot)
                continue;
            const uint32_t behind = lead - reach(m, i);
            s.window.behindMax = std::max(s.window.behindMax, behind);
            s.window.behindSum += behind;
            ++s.window.behindSamples;
        }
    }

    // Every 100 ms of a started match: the match frame, how far each member's inputs trail and who is away go to the Holdback; a member
    // it names hears why (Reject: the page stops with the reason) and is dropped like one who left, so the others play on
    void Server::holdbackTick(Match &m, const Lobby &l)
    {
        const Clock::time_point now = Clock::now();
        if (now - m.lastHoldback < std::chrono::milliseconds(100))
            return;
        m.lastHoldback = now;
        // each seat's numbers, as they are; judgeSeats leaves out every seat that plays no member (gone, or a joiner catching up: its seat
        // is the bot's)
        std::vector<JudgedSeat> seats;
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            const Slot &s = m.slots[i];
            JudgedSeat j;
            j.gone = s.gone, j.connected = static_cast<bool>(s.peer), j.catchingUp = s.bot, j.away = s.away, j.path = s.path;
            if (!s.gone)
            {
                j.reach = reach(m, i);
                j.nextMissing = m.inputs.nextMissing(static_cast<int>(i));
                if (j.connected)
                {
                    j.rttHighMs = rttHighOf(s.peer);
                    j.usualMs = s.rtt.empty() ? j.rttHighMs : s.rtt.baseMs();
                    j.spreadMs = s.rtt.spreadMs();
                }
            }
            seats.push_back(j);
        }
        const double frameMs = proto::frameMs(m.step);
        const SeatJudging judged = judgeSeats(seats, frameMs);
        const uint32_t frame = judged.frame;
        const std::vector<Holdback::Member> &members = judged.holdback;
        const std::vector<PaceWatch::Member> &watched = judged.pace;
        for (size_t i = 0; i < m.slots.size() && i < members.size(); ++i)
            if (members[i].active)
                m.slots[i].window.holdBehindMax = std::max(m.slots[i].window.holdBehindMax, members[i].behind);
        const double t = std::chrono::duration<double>(now.time_since_epoch()).count();
        const int hz = 60 / std::max(1, m.step);
        if (frame != 0xFFFFFFFFu)
        {
            const PaceWatch::Note note = m.paceWatch.update(t, frame, hz, watched);
            if (note.slot != m.held.slot || note.cause != m.held.cause)
            {
                m.held = note;
                sendHold(l, note);
            }
        }
        const Holdback::Decision d = m.holdback.update(t, frame == 0xFFFFFFFFu ? 0u : frame, hz, members);
        if (d.slot < 0)
            return;
        Slot &s = m.slots[static_cast<size_t>(d.slot)];
        char why[200];
        if (d.reason == Holdback::Reason::Away)
            std::snprintf(why, sizeof why, "you were taken out of the match: your game was in the background for over %.0f s, which stops "
                          "everyone (the others play on)", Holdback::kAwaySec);
        else
            std::snprintf(why, sizeof why, "you were taken out of the match: your device or connection could not keep up (the match ran at "
                          "%.0f of %d frames a second; the others play on)", d.pace, hz);
        send(s.peer, proto::kControl, proto::encode(proto::Reject{why}), true);
        const char *reason = d.reason == Holdback::Reason::Away ? "away" : "slow";
        log("lobby %s: %s held the match back (%s, pace %.1f of %d frames/s): taken out", l.code.c_str(), s.name.c_str(), reason, d.pace, hz);
        char ev[160];
        std::snprintf(ev, sizeof ev, " reason=%s pace=%.1f hz=%d", reason, d.pace, hz);
        diagEvent(l, "event=dropped player=" + s.name + ev);
        dropSlot(m, d.slot);
    }

    void Server::sendHold(const Lobby &l, const PaceWatch::Note &note)
    {
        std::string line = "HOLD " + l.code + " ";
        if (note.slot < 0)
            line += "-";
        else
            line += std::to_string(note.slot) + (note.cause == PaceWatch::Cause::Connection ? " connection" : " device");
        for (int c : l.members)
            if (conns_[static_cast<size_t>(c)]->wire >= 3)
                conns_[static_cast<size_t>(c)]->link->sendLine(line);
    }

    void Server::clearHold(Match &m)
    {
        if (m.held.slot < 0)
            return;
        m.held = {};
        sendHold(lobbies_[static_cast<size_t>(m.lobby)], m.held);
    }

    void Server::diagTick(Match &m, const Lobby &l)
    {
        if (cfg_.diagEveryMs <= 0)
            return;
        sampleBehind(m);
        const Clock::time_point now = Clock::now();
        if (now - m.lastDiag < std::chrono::milliseconds(cfg_.diagEveryMs))
            return;
        m.lastDiag = now;
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            Slot &s = m.slots[i];
            Slot::InputWindow w = s.window;
            s.window = {};
            if (s.gone || !s.peer)
                continue;
            const uint32_t rtt = rttOf(s.peer);
            char stats[320];
            std::snprintf(stats, sizeof stats, " rtt_ms=%u rtt_high_ms=%u rtt_level_ms=%u in_pkts=%u out_pkts=%u in_gap_avg_ms=%.0f in_gap_max_ms=%.0f behind_max=%u behind_avg=%.1f hold_behind_max=%u away=%d rb_budget=%u state_kb=%u", rtt,
                          rttHighOf(s.peer), s.rtt.riseLevel(), w.packets, w.outPackets, w.packets ? w.gapSumMs / w.packets : 0.0, w.gapMaxMs, w.behindMax,
                          w.behindSamples ? w.behindSum / w.behindSamples : 0.0, w.holdBehindMax, s.away ? 1 : 0, s.budget, s.stateSent / 1024u);
            std::string clockStats;   // on the clock: how far its game trails the sealed frames (frames), and its proposals' slack
            if (m.clock.on && m.clock.moving && !s.bot)
            {
                const uint32_t game = reach(m, i);
                double least = 0, median = 0, low = 0, p1 = 0;
                int late = 0, n = 0;
                char c[160];
                std::snprintf(c, sizeof c, " clock_lag=%d", static_cast<int>(m.clock.sealed) - static_cast<int>(game));
                clockStats = c;
                if (m.clock.slack[i].summary(least, median, low, late, n, p1))
                {
                    std::snprintf(c, sizeof c, " slack_min_ms=%.0f slack_p1_ms=%.0f slack_p10_ms=%.0f slack_med_ms=%.0f slack_late=%d slack_n=%d", least, p1,
                                  low, median, late, n);
                    clockStats += c;
                }
            }
            std::string paceStats;   // --thin-pace: the base round trip its frames are judged against, and how late they are now
            if (cfg_.thinPace && s.thin && s.peer.ws)
                paceStats = " pace_base_ms=" + std::to_string(s.peer.ws->link->lagBaseUs() / 1000u) + " pace_late_ms=" +
                            std::to_string(s.peer.ws->link->lateUs() / 1000u);
            diagEvent(l, "player=" + s.name + " slot=" + std::to_string(i) + " transport=" + (s.peer.ws ? "ws" : "enet") + " hz=" +
                             std::to_string(60 / m.step) + " delay=" + std::to_string(s.advised) + stats + clockStats + paceStats);
        }
        if (Slot *copy = refereeOf(m); copy && copy->peer)   // how the copy keeps up (on another machine: its hop)
        {
            const Match::CopyWait w = m.copyWait;
            m.copyWait = {};
            char stats[160];
            std::snprintf(stats, sizeof stats, " rtt_ms=%u hash_wait_avg_ms=%.1f hash_wait_max_ms=%.1f frames=%u",
                          copy->peer.enet ? copy->peer.enet->roundTripTime : copy->peer.ws->link->rttMs(),
                          w.frames ? w.sumMs / w.frames : 0.0, w.maxMs, w.frames);
            diagEvent(l, std::string("event=copy_view") + stats);
        }
    }

    int Server::leastUsedSpecies(const std::vector<std::string> &monsters)
    {
        int best = 0, bestCount = wotm_monsters::kMaxOfOne;
        for (int species = 1; species < 16; ++species)
        {
            if (!wotm_monsters::playable(species))
                continue;
            const int n = static_cast<int>(std::count_if(monsters.begin(), monsters.end(),
                                                         [&](const std::string &x) { return std::atoi(x.c_str()) == species; }));
            if (n < bestCount)
                best = species, bestCount = n;
        }
        return best;
    }

    std::string Server::settingsLine(const Lobby &l) const
    {
        return "SETTINGS " + l.code + " stage=" + l.stage + " wins=" + std::to_string(l.wins) + " mods=" + l.mods +
               (l.voiceOff ? " voice=0" : "") + (l.world && l.worldBotsOff ? " bots=0" : "");
    }

    void Server::sendSettings(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        const std::string line = settingsLine(l);
        for (int m : l.members)
            conns_[static_cast<size_t>(m)]->link->sendLine(line);
    }

    // members stay in the lobby during the match (the launcher goes back to it when the game closes)
    void Server::startMatch(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        std::vector<int> seated = fighters(l);   // the watchers take no seat
        if (seated.size() > static_cast<size_t>(seatsOf(l)))   // never more fighters than seats: the admission counts every member, and
            seated.resize(static_cast<size_t>(seatsOf(l)));    // this is its last guard (the others take none and join the next fight)
        if (l.match || seated.empty())
            return;
        auto m = std::make_unique<Match>();
        m->lobby = li;
        m->created = Clock::now();
        const int humans = static_cast<int>(seated.size());
        m->botsOff = l.world && l.worldBotsOff;
        l.worldStarter = -1;
        // a bots-off fight parks its free seats (--world-park-seats) when every member knows parked seats (proto::kWirePark)
        const bool parkWanted = m->botsOff && cfg_.worldParkSeats;
        m->parked = parkWanted && std::all_of(seated.begin(), seated.end(),
                                              [&](int ci) { return conns_[static_cast<size_t>(ci)]->wire >= proto::kWirePark; });
        if (m->parked)
            m->gamePlayers = proto::parkedGamePlayers(humans, cfg_.maxPlayers);
        if (parkWanted && !m->parked)
            log("lobby %s: a member's build does not know parked seats: this bots-off fight seats only the humans", l.code.c_str());
        // a world fight whose members all know drop-in (proto::kWireDropIn) seats every place so that a late joiner has a bot's seat
        // to take, unless the countdown starter turned bots off (humans only; a mid-fight joiner restarts the fight on the same city) and
        // the free seats are not parked
        m->dropIn = l.world && (!m->botsOff || m->parked) &&
                    std::all_of(seated.begin(), seated.end(), [&](int ci) { return conns_[static_cast<size_t>(ci)]->wire >= proto::kWireDropIn; });
        const int players = m->dropIn ? cfg_.maxPlayers : humans;
        // the server clock (docs/investigacoes/2026-12-06/server-clock): a world fight whose members all know it, with or without the
        // server's copy (its host may be asleep or still booting: docs/investigacoes/2026-12-15/global-lag); sealing needs no copy. With
        // --private-clock a private lobby's match too (#525)
        const bool clockWanted = cfg_.serverClock && (l.world || cfg_.privateClock);
        m->clock.on = clockWanted && std::all_of(seated.begin(), seated.end(),
                                                 [&](int ci) { return conns_[static_cast<size_t>(ci)]->wire >= proto::kWireClock; });
        if (clockWanted && !m->clock.on)
            log("lobby %s: a member's build does not know the server clock: this fight runs in lockstep", l.code.c_str());
        const uint32_t seed = static_cast<uint32_t>(rng_() % 0x7FFFFFFEull) + 1u;
        std::vector<std::string> halfRateNames;   // members whose device asked for 30 Hz
        for (int ci : seated)
            if (conns_[static_cast<size_t>(ci)]->halfRate)
                halfRateNames.push_back(conns_[static_cast<size_t>(ci)]->name);
        const bool halfRate = !halfRateNames.empty();
        const int step = proto::matchStep(players, halfRate);
        m->step = step;
        m->seed = seed;
        m->halfRate = halfRate;
        m->slots.resize(static_cast<size_t>(players));
        m->monsters.resize(static_cast<size_t>(players));
        // the city's big version when it is one, unless a fighter can't play it (below); a seat's drawing follows the version
        m->bigMap = bigMapFight(l);
        const auto drawSeat = [&](int i) {
            const Conn &c = *conns_[static_cast<size_t>(seated[static_cast<size_t>(i)])];
            Slot &s = m->slots[static_cast<size_t>(i)];
            s.thin = thinPlayerFor(*m, c, static_cast<size_t>(i), false, m->bigMap);
            s.hashFrom = s.thin ? kNoFrame : 0u;   // a thin seat: no game, no hashes, never in the quorum
            s.sceneSeat = s.thin ? static_cast<uint8_t>(i) : uint8_t(0);
        };
        for (int i = 0; i < humans; ++i)
        {
            const Conn &c = *conns_[static_cast<size_t>(seated[static_cast<size_t>(i)])];
            Slot &s = m->slots[static_cast<size_t>(i)];
            s.token = newToken();
            s.name = c.name;
            s.country = c.country;
            s.via = c.path;
            s.halfRate = c.halfRate;
            s.streamable = c.demote && c.wire >= proto::kWireStreamFirst;
            s.helloWire = c.wire;
            s.repairable = c.repair;
            drawSeat(i);
            m->monsters[static_cast<size_t>(i)] = c.pick.text();
        }
        // a fighter that can't play the city's big version in this fight (a 64 MB game, or a 30 Hz device whose seat is not thin: its
        // copy host left after it joined, the clock is off, ...): the fight plays the city's stock version, which every game loads, and
        // the seats' drawing is decided again for it
        if (m->bigMap)
            for (int i = 0; i < humans; ++i)
                if (const Conn &c = *conns_[static_cast<size_t>(seated[static_cast<size_t>(i)])];
                    bigMapHeldSeat(c, l, *m, i) != wotm::worldstages::BigMapPlay::plays)
                {
                    log("lobby %s: %s can't play the big map on stage %s in this fight: it plays the stock version", l.code.c_str(), c.name.c_str(),
                        l.stage.c_str());
                    m->bigMap = false;
                    for (int k = 0; k < humans; ++k)
                        drawSeat(k);
                    break;
                }
        std::vector<std::string> botSeats;
        for (size_t k = static_cast<size_t>(humans); k < m->slots.size(); ++k)
        {
            Slot &s = m->slots[k];
            s.bot = s.gone = true;
            s.name = "CPU" + std::to_string(k + 1);
            int species = 1;   // the lowest stock species nobody holds
            while (species < 16 && (!wotm_monsters::playable(species) ||
                                    std::find(m->monsters.begin(), m->monsters.end(), std::to_string(species)) != m->monsters.end()))
                ++species;
            m->monsters[k] = std::to_string(species < 16 ? species : leastUsedSpecies(m->monsters));   // past the ten species (16 seats)
            botSeats.push_back(std::to_string(k));
        }
        m->bots = join(botSeats, ",");
        // --world-bigmap-monsters: on a big-map city whose players all draw the copy's stream, the AIs go past slot 16. Every game of
        // the fight forms it on the past-16 tables, so every member and every watcher waiting for it knows past16 (kWirePast16), and
        // every watcher draws too (a thin spectator, within thinSpectators); one that does not keeps the fight at its seats' monsters
        const auto knows = [&](int ci) { return conns_[static_cast<size_t>(ci)]->wire >= proto::kWirePast16; };
        std::vector<int> watching;
        for (int ci : l.members)
            if (conns_[static_cast<size_t>(ci)]->watcher)
                watching.push_back(ci);
        m->past16 = cfg_.worldBigMapMonsters > 0 && m->bigMap && m->dropIn && !m->parked && m->clock.on &&
                    std::all_of(m->slots.begin(), m->slots.begin() + humans, [](const Slot &s) { return s.thin; }) &&
                    std::all_of(seated.begin(), seated.end(), knows) && std::all_of(watching.begin(), watching.end(), knows) &&
                    std::all_of(watching.begin(), watching.end(), [&](int ci) { return conns_[static_cast<size_t>(ci)]->thin; }) &&
                    static_cast<int>(watching.size()) <= cfg_.thinSpectators;
        // --world-bigmap-seats: when every member and waiting watcher also knows seats past 16 (kWireSeatsPast16), the fight's AIs are seats,
        // up to that many: bots a thin joiner that knows them can take. Its monsters are capped by those seats (a world of fewer than 4
        // seats would cap them below the setting: 26 AIs past its seats)
        const auto knowsSeats = [&](int ci) { return conns_[static_cast<size_t>(ci)]->wire >= proto::kWireSeatsPast16; };
        const bool seatsPast16 = m->past16 && cfg_.worldBigMapSeats > players && std::all_of(seated.begin(), seated.end(), knowsSeats) &&
                                 std::all_of(watching.begin(), watching.end(), knowsSeats);
        const int monsters = m->past16 ? bigMapFightMonsters(seatsPast16 ? cfg_.worldBigMapSeats : players, cfg_.worldBigMapMonsters)
                                       : worldFightMonsters(players, cfg_.worldMonsters);
        if (m->dropIn && !m->parked)   // --world-monsters past the seats: the game's own AIs after them, on no seat (none when parked)
            for (int k = players; k < monsters; ++k)
                if (const int species = leastUsedSpecies(m->monsters))
                    m->monsters.push_back(std::to_string(species));
        if (seatsPast16)
        {
            for (size_t k = m->slots.size(); k < std::min(static_cast<size_t>(cfg_.worldBigMapSeats), m->monsters.size()); ++k)
            {
                Slot &s = m->slots.emplace_back();
                s.bot = s.gone = true;
                s.name = "CPU" + std::to_string(k + 1);
                botSeats.push_back(std::to_string(k));
            }
            m->bots = join(botSeats, ",");
        }
        const int seats = static_cast<int>(m->slots.size());
        for (Slot &s : m->slots)
        {
            s.need.assign(static_cast<size_t>(seats), 0u);
            s.sent.assign(static_cast<size_t>(seats), 0u);
        }
        for (int i = 0; i < humans; ++i)
            conns_[static_cast<size_t>(seated[static_cast<size_t>(i)])]->link->sendLine(
                matchLine(l, *m, static_cast<size_t>(i), m->slots[static_cast<size_t>(i)].token) +
                (m->slots[static_cast<size_t>(i)].thin ? " thin=1" : ""));
        std::vector<std::string> names;
        for (const Slot &s : m->slots)
            names.push_back(s.name);
        log("lobby %s: match with %d player(s) (%s), stage %s, %d win(s), seed %u, %d Hz%s", l.code.c_str(), seats, join(names, ",").c_str(),
            l.stage.c_str(), l.wins, seed, 60 / step, halfRate ? (" (30 Hz device: " + join(halfRateNames, ",") + ")").c_str() : "");
        l.match = std::move(m);
        if (l.world)
        {
            if (!(l.worldRestarted && l.worldEndsAt != Clock::time_point{} && cfg_.worldRotateMs > 0))
            {
                l.worldEndsAt = Clock::now() + std::chrono::milliseconds(cfg_.worldRotateMs);
                l.worldVote.clear();
            }
        }
        l.diagFile = archive_.begin(l.code, "match");
        diagEvent(l, "event=match_start players=" + std::to_string(seats) + " hz=" + std::to_string(60 / step) + " half_rate_member=" +
                         (halfRate ? "1" : "0") + " stage=" + l.stage + " wins=" + std::to_string(l.wins) + " mods=" + (l.mods.empty() ? "none" : l.mods));
        if (l.world)
            startCopy(l, *l.match);
        for (int ci : l.members)   // the watchers waiting in the lobby see the fight from its first frame (after the copy: a thin one draws it)
            if (Conn &w = *conns_[static_cast<size_t>(ci)]; w.watcher)
            {
                // a fight past 16 counts its waiting watchers (each draws and knows past16), so one that would run it here is only one
                // with no copy drawing the fight: it waits in the lobby for the next one (no ERROR: no request of its waits on this)
                // so does a 30 Hz device the fight on a big map would not draw (no copy, or the thin places taken)
                if (bigMapJoinFight(w, l, true, -1) == wotm::worldstages::BigMapPlay::plays && (!l.match->past16 || thinFor(l, *l.match, w)))
                    addWatcher(l, *l.match, w, false);
            }
    }

    // ---- the server's own copy of a world fight (docs/investigacoes/2026-12-05/server-sim) ----

    std::vector<std::string> Server::copyEnvironment(const Lobby &l, const Match &m, const Slot &copy) const
    {
        // what a member's MATCH line gives its game (tools/net_lobby.py match_env, web/lobby.js matchEnv), then the copy's role: a
        // spectator the server trusts, headless and silent, with no settings file and no movies (a match plays none in its frames)
        std::vector<std::string> env = {
            "WOTM_NET=127.0.0.1:" + std::to_string(cfg_.port),
            "WOTM_NETTOKEN=" + copy.token,
            "WOTM_NETNAME=server",
            "WOTM_MATCH=" + join(m.monsters, ",") + "," + l.stage,
            "WOTM_PLAYERS=" + std::to_string(m.slots.size()),
            "WOTM_FIXEDSTEP=" + std::to_string(m.step),
            "WOTM_SEED=" + std::to_string(m.seed),
            "WOTM_KILLTARGET=" + std::to_string(l.wins),
            "WOTM_MODIFIERS=" + l.mods,
            "WOTM_LOCALPLAYER=1",
            "WOTM_NETWATCH=1",
            "WOTM_NETSIM=1",
            "WOTM_HEADLESS=1",
            "WOTM_MUTE=1",
            "WOTM_SETTINGS=0",
            "WOTM_VBLANK_SPIN=0",   // nothing to present on time: its clock thread sleeps to each vblank instead of spinning
            "PS2X_SKIP_MOVIES=1",
            "PS2X_SKIP_CMOVIE=1",
        };
        if (m.dropIn)
            env.push_back("WOTM_NETBOTS=" + m.bots);
        if (m.parked)
            env.push_back("WOTM_NETPARK=" + std::to_string(m.gamePlayers));
        if (copy.lateCopy)   // the fight runs already: it takes a member's state first, as a watcher joining mid-fight does
            env.push_back("WOTM_NETJOIN=1");
        if (m.past16)   // the AIs past slot 16 on the past-16 tables, as the players' MATCH says (past16=1)
            env.push_back("WOTM_PAST16=1");
        if (m.bigMap)   // the stage's big-map version, as the players' MATCH says (bigmap=1)
            env.push_back("WOTM_BIGMAP=1");
        if (cfg_.thinStream && cfg_.spectateDelayMs == 0)   // it records its drawing for the thin spectators (none with a spectate delay)
            env.push_back("WOTM_THIN_STREAM=1");
        if (!cfg_.simIso.empty())
            env.push_back("PS2X_CD_IMAGE=" + cfg_.simIso);
        env.insert(env.end(), cfg_.simEnv.begin(), cfg_.simEnv.end());
        return env;
    }

    bool Server::startCopy(Lobby &l, Match &m, bool midFight)
    {
        if (!cfg_.simStart && cfg_.simExe.empty() && cfg_.copySecret.empty())
            return false;
        Slot s;
        s.watcher = true;
        s.referee = !midFight;
        s.lateCopy = s.joiner = s.memberState = midFight;
        s.token = newToken();
        s.name = "(server)";   // no player can take it: names are letters, digits, _ and - (proto::cleanName)
        s.reservedAt = Clock::now();
        s.hashFrom = kNoFrame;
        s.need.assign(m.slots.size(), midFight ? kNoFrame : 0u);   // in from the first frame, or from the state's (beginTransfer)
        s.sent = s.need;
        const auto gone = std::find_if(m.watchers.begin(), m.watchers.end(), [](const Slot &w) { return w.gone && !w.peer; });
        const size_t at = static_cast<size_t>(gone - m.watchers.begin());
        if (gone != m.watchers.end())
            *gone = std::move(s);
        else
            m.watchers.push_back(std::move(s));
        const std::vector<std::string> env = copyEnvironment(l, m, m.watchers[at]);
        std::string err;
        bool ok = false;
        if (cfg_.simStart)
        {
            ok = cfg_.simStart(env);
            if (!ok)
                err = "the stand-in refused";
        }
        else if (cfg_.simExe.empty())
            ok = startRemoteCopy(l, m, env, err);
        else
        {
            auto child = std::make_unique<ChildProcess>();
            ok = child->start(copyhost::processSpec(cfg_.simExe, cfg_.simElf, cfg_.simLogDir, l.code, env), err);
            if (ok)
                m.copy = std::move(child);
        }
        if (!ok)
        {
            m.watchers[at].gone = true;
            log("lobby %s: the server's copy of the fight did not start (%s): the fight goes on without it", l.code.c_str(), err.c_str());
            diagEvent(l, "event=sim_failed why=" + err.substr(0, err.find(' ')));
            if (midFight)
                copyNotComingBack(m);
            else
            {
                m.copyRestarting = false, m.copyGoneAt = {};
                dropThinSpectators(m, "the server could not draw this fight; watch again");
                dropThinPlayers(m, "the server could not draw this fight; join again");
            }
            return false;
        }
        if (!midFight)
            m.referee = static_cast<int>(at);
        log("lobby %s: the server's copy of the fight starts%s%s", l.code.c_str(),
            !m.copy ? "" : m.copy->pid() > 0 ? (" (pid " + std::to_string(m.copy->pid()) + ")").c_str() : " on the copy host",
            midFight ? " in the fight in progress, from a member's state" : "");
        diagEvent(l, midFight ? "event=sim_start mid_fight=1" : "event=sim_start");
        return true;
    }

    bool Server::startRemoteCopy(const Lobby &l, Match &m, const std::vector<std::string> &env, std::string &err)
    {
        if (copyHost_ < 0)
        {
            err = "no-host";   // its machine is stopped or still booting
            return false;
        }
        for (const std::string &e : env)   // the line carries one word per variable
            if (e.find_first_of(" \t\r\n") != std::string::npos)
            {
                err = "spaces in " + e.substr(0, e.find('='));
                return false;
            }
        const std::string id = l.code + "-" + std::to_string(nextCopyId_++);
        auto state = std::make_shared<RemoteCopy::State>();
        remoteCopies_[id] = state;
        const int host = copyHost_;
        if (!sendToCopyHost("COPY START " + id + " " + l.code + " " + join(env, " ")))   // the host is gone with its copies
        {
            err = "no-host";
            return false;
        }
        m.copy = std::make_unique<RemoteCopy>(id, state, [this, host](const std::string &line) {
            if (copyHost_ == host)
                sendToCopyHost(line);
        });
        return true;
    }

    void Server::copyHostHello(int ci, const std::vector<std::string> &w)
    {
        // on the copy port (a plain TCP connection on the internal address): COPYHOST once, then the proof of the secret for its own
        // nonce; anything else, a second COPYHOST or a wrong proof closes it
        Conn &c = *conns_[static_cast<size_t>(ci)];
        auto *tcp = static_cast<LineSocket *>(c.link.get());
        const Clock::time_point now = Clock::now();
        copyProofFails_.erase(std::remove_if(copyProofFails_.begin(), copyProofFails_.end(),
                                             [&](Clock::time_point t) { return now - t > std::chrono::milliseconds(cfg_.copyProofWindowMs); }),
                              copyProofFails_.end());
        if (w[0] == "COPYHOST" && c.copyNonce.empty() && copyProofFails_.size() >= static_cast<size_t>(cfg_.copyProofFailures))
        {
            c.link->sendLine("ERROR copy-host-busy");   // too many wrong proofs lately: nobody gets a challenge for a while
            retireTcp(std::move(*tcp), now);   // its COPYPROOF may be on its way: drained, not reset
            return;
        }
        if (w[0] == "COPYHOST" && c.copyNonce.empty() && w.size() >= 3 && w[1] == std::to_string(copyhost::kVersion) && w[2].size() >= 16u &&
            w[2].size() <= 64u)
        {
            c.copyNonce = copyhost::nonce();
            c.copyHostNonce = w[2];
            c.link->sendLine("COPYCHALLENGE " + c.copyNonce + " " + copyhost::proof(cfg_.copySecret, "server", w[2]));
            return;
        }
        if (w[0] == "COPYPROOF" && w.size() >= 2 && !c.copyNonce.empty() &&
            copyhost::sameProof(w[1], copyhost::proof(cfg_.copySecret, "host", c.copyNonce)))
        {
            if (copyHost_ >= 0)   // one host at a time: the newer (its machine restarted before the old connection closed)
            {
                Conn &old = *conns_[static_cast<size_t>(copyHost_)];
                old.link->sendLine("ERROR copy-host-replaced");
                retireTcp(std::move(static_cast<LineSocket &>(*old.link)), Clock::now());
                copyHostGone();
            }
            c.copyHost = true;
            copyHost_ = ci;
            c.copySession = copyhost::Session(cfg_.copySecret, c.copyHostNonce, c.copyNonce);
            c.copyHeard = now;
            sendToCopyHost("COPYHOST ok");
            log("a copy host connected: the world's fights get their copy there");
            for (Lobby &l : lobbies_)   // a world fight that began with no host gets its copy now, from a member's state (drop-in's)
                if (l.world && l.match && l.match->started && l.match->dropIn && !l.match->copy)
                    startCopy(l, *l.match, true);
            if (!cfg_.copyWake.empty() && cfg_.world)
            {
                copyMayBeRunning_ = true;
                copyBudgetCheckedAt_ = now;
                if (!copyWanted(now) && !copyIdleArmed_)
                {
                    copyIdleArmed_ = true;
                    copyIdleSince_ = now;
                }
            }
            return;
        }
        if (w[0] == "COPYPROOF")
            copyProofFails_.push_back(now);
        log("a copy host was refused (%s)", w[0].c_str());
        c.link->sendLine("ERROR copy-host-refused");
        retireTcp(std::move(*tcp), Clock::now());
    }

    bool Server::sendToCopyHost(const std::string &line)
    {
        Conn &c = *conns_[static_cast<size_t>(copyHost_)];
        if (c.link->sendLine(c.copySession.seal("server", line)))
        {
            c.copySent = Clock::now();
            return true;
        }
        log("a send to the copy host failed");
        copyHostGone();
        return false;
    }

    void Server::tickCopyHost()
    {
        const Clock::time_point now = Clock::now();
        for (auto &cp : conns_)   // a copy port connection has copyProofTimeoutMs to prove itself
            if (cp && cp->onCopyPort && !cp->copyHost && cp->link->open() &&
                now - cp->acceptedAt > std::chrono::milliseconds(cfg_.copyProofTimeoutMs))
            {
                cp->link->sendLine("ERROR copy-host-refused");
                retireTcp(std::move(static_cast<LineSocket &>(*cp->link)), Clock::now());
            }
        if (copyHost_ < 0)
            return;
        Conn &c = *conns_[static_cast<size_t>(copyHost_)];
        if (now - c.copyHeard > std::chrono::milliseconds(cfg_.copyHostSilenceMs))
        {
            log("the copy host said nothing for %d ms", cfg_.copyHostSilenceMs);
            static_cast<LineSocket &>(*c.link).close();
            copyHostGone();
        }
        else if (now - c.copySent >= std::chrono::milliseconds(cfg_.copyHostPingMs))
            sendToCopyHost("COPY PING");
    }

    // a whole non-negative number, or -1
    static long wholeNumber(const std::string &s)
    {
        if (s.empty() || s.size() > 9u || s.find_first_not_of("0123456789") != std::string::npos)
            return -1;
        return std::atol(s.c_str());
    }

    void Server::copyHostLine(int ci, std::string line)
    {
        Conn &c = *conns_[static_cast<size_t>(ci)];
        if (!c.copySession.open("host", line))   // not the host's next line: something between the two
        {
            log("a line on the copy host's connection has no valid MAC: it is closed");
            c.link->sendLine("ERROR copy-host-refused");
            retireTcp(std::move(static_cast<LineSocket &>(*c.link)), Clock::now());
            return;
        }
        c.copyHeard = Clock::now();
        const std::vector<std::string> w = proto::words(line);
        // COPY STARTED <id> <pid> | COPY FAILED <id> <why> | COPY EXIT <id> <status> | COPY PING
        const auto it = w.size() >= 3 && w[0] == "COPY" ? remoteCopies_.find(w[2]) : remoteCopies_.end();
        if (it == remoteCopies_.end())
            return;
        RemoteCopy::State &s = *it->second;
        if (w[1] == "STARTED" && w.size() >= 4)
            s.pid = wholeNumber(w[3]);
        else if (w[1] == "FAILED")
        {
            log("the copy host could not start copy %s: %s", w[2].c_str(), join(std::vector<std::string>(w.begin() + 3, w.end()), " ").c_str());
            s.running = false, s.status = copyhost::kStartFailed;
            remoteCopies_.erase(it);
        }
        else if (w[1] == "EXIT" && w.size() >= 4 && wholeNumber(w[3]) >= 0)
        {
            s.running = false, s.status = static_cast<int>(wholeNumber(w[3]));
            remoteCopies_.erase(it);
        }
    }

    void Server::copyHostGone()
    {
        if (copyHost_ < 0)
            return;
        log("the copy host went away%s", remoteCopies_.empty() ? "" : ": the copies it ran are out of their fights");
        for (auto &kv : remoteCopies_)
            kv.second->running = false, kv.second->status = copyhost::kHostGone;
        remoteCopies_.clear();
        conns_[static_cast<size_t>(copyHost_)]->copyHost = false;
        copyHost_ = -1;
        if (!copyMayBeRunning_)
            copyIdleArmed_ = false;
    }

    namespace
    {
        // single-token diagnostic reason from a wake script's first non-empty output line
        std::string sanitizeWakeWhy(const std::string &raw, int fallbackStatus)
        {
            std::string line;
            size_t i = 0;
            while (i < raw.size())
            {
                const size_t nl = raw.find('\n', i);
                const std::string part = raw.substr(i, nl == std::string::npos ? std::string::npos : nl - i);
                size_t a = 0, b = part.size();
                while (a < b && std::isspace(static_cast<unsigned char>(part[a])))
                    ++a;
                while (b > a && std::isspace(static_cast<unsigned char>(part[b - 1])))
                    --b;
                if (b > a)
                {
                    line = part.substr(a, b - a);
                    break;
                }
                if (nl == std::string::npos)
                    break;
                i = nl + 1;
            }
            if (line.empty())
                return "exit-" + std::to_string(fallbackStatus);
            std::string out;
            out.reserve(std::min<size_t>(line.size(), 120u));
            bool lastSep = false;
            for (char ch : line)
            {
                if (out.size() >= 120u)
                    break;
                const unsigned char u = static_cast<unsigned char>(ch);
                if (std::isalnum(u) || ch == '-' || ch == '_' || ch == '.' || ch == ':' || ch == '/' || ch == '=' || ch == '(' || ch == ')')
                {
                    out.push_back(ch);
                    lastSep = false;
                }
                else if (!lastSep && !out.empty())
                {
                    out.push_back('_');
                    lastSep = true;
                }
            }
            while (!out.empty() && out.back() == '_')
                out.pop_back();
            return out.empty() ? ("exit-" + std::to_string(fallbackStatus)) : out;
        }

        std::vector<std::string> wakeEnvironment(const std::vector<std::string> &extra)
        {
            std::map<std::string, std::string> vars;
            vars["PATH"] = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
            auto keep = [&](const char *entry) {
                const char *eq = std::strchr(entry, '=');
                if (!eq || eq == entry)
                    return;
                const std::string key(entry, static_cast<size_t>(eq - entry));
                if (key == "PATH" || key == "HOME" || key == "TMPDIR" || key.rfind("COPY_VM_", 0) == 0)
                    vars[key] = eq + 1;
            };
#ifdef __APPLE__
            char **envp = *_NSGetEnviron();
#else
            char **envp = environ;
#endif
            if (envp)
                for (char **p = envp; *p; ++p)
                    keep(*p);
#endif
            for (const std::string &e : extra)
            {
                const size_t eq = e.find('=');
                if (eq != std::string::npos && eq > 0)
                    vars[e.substr(0, eq)] = e.substr(eq + 1);
            }
            std::vector<std::string> out;
            out.reserve(vars.size());
            for (const auto &kv : vars)
                out.push_back(kv.first + "=" + kv.second);
            return out;
        }
    }

    // the copy VM is wanted while someone plays in the world: a world seat's real input within the last copyIdleSleepMs. A member or a
    // watcher that only sits there (an idle tab, a script that joins now and then) never keeps it up
    bool Server::copyWanted(Clock::time_point now) const
    {
        return cfg_.world && worldPlayedAt_ != Clock::time_point{} && now - worldPlayedAt_ < std::chrono::milliseconds(cfg_.copyIdleSleepMs);
    }

    void Server::copyWakeDiag(const std::string &text)
    {
        if (!cfg_.world || lobbies_.empty())
            return;
        const Lobby &l = lobbies_.front();
        const std::string file = l.diagFile.empty() ? archive_.reportsFile() : l.diagFile;
        diagLine(file, "src=server lobby=" + l.code + " " + text);
    }

    // enforce's report of the month's use, as copy_vm.sh prints it ("ok month=<YYYY-MM> used=<h>h (<s>s) budget=<h>h ..."): the first
    // report in a month at or past 50% of the budget, and the first at or past 80%, each raise a budget alert once. The log line's
    // "copy budget alert:" is what a log-based alert in Cloud Logging matches (docs/ONLINE.md)
    void Server::checkCopyBudget(const std::string &out)
    {
        const std::string month = wordValue(out, "month"), used = wordValue(out, "used"), budget = wordValue(out, "budget");
        if (month.empty() || month.size() > 7u || month.find_first_not_of("0123456789-") != std::string::npos || used.size() < 2u ||
            used.back() != 'h' || budget.size() < 2u || budget.back() != 'h')
            return;
        const std::string usedHours = used.substr(0, used.size() - 1);
        char *end = nullptr;
        const double usedH = std::strtod(usedHours.c_str(), &end);
        const int budgetH = std::atoi(budget.c_str());
        if (end == usedHours.c_str() || *end != '\0' || budgetH <= 0 || usedHours.find_first_not_of("0123456789.") != std::string::npos)
            return;
        if (month != copyBudgetAlertMonth_)
        {
            copyBudgetAlertMonth_ = month;
            copyBudgetAlerted_ = 0;
        }
        for (const int pct : {50, 80})
        {
            if (usedH * 100.0 < budgetH * static_cast<double>(pct) || copyBudgetAlerted_ >= pct)
                continue;
            copyBudgetAlerted_ = pct;
            log("copy budget alert: %d%% of the copy VM's monthly hours used (%sh of %dh, month %s)", pct, usedHours.c_str(), budgetH,
                month.c_str());
            copyWakeDiag("event=copy_budget_alert pct=" + std::to_string(pct) + " month=" + month + " used_h=" + usedHours +
                         " budget_h=" + std::to_string(budgetH));
        }
    }

    void Server::launchCopyWake(const std::string &action)
    {
        const Clock::time_point now = Clock::now();
        if (action == "start")
        {
            copyWakeLastAt_ = now;
            copyWakeEver_ = true;
        }
        else if (action == "stop")
            copyIdleArmed_ = false;
        else if (action == "enforce")
            copyBudgetCheckedAt_ = now;
        ChildProcess::Spec spec;
        spec.program = cfg_.copyWake;
        spec.args = {action};
        spec.env = wakeEnvironment(cfg_.copyWakeEnv);
        spec.captureOutput = true;
        auto proc = std::make_unique<ChildProcess>();
        std::string err;
        if (!proc->start(spec, err))
        {
            const std::string why = sanitizeWakeWhy(err, -1);
            log("copy wake: %s %s did not start: %s", cfg_.copyWake.c_str(), action.c_str(), err.c_str());
            const char *ev = action == "start" ? "copy_wake_failed" : action == "stop" ? "copy_sleep_failed" : "copy_enforce_failed";
            copyWakeDiag(std::string("event=") + ev + " why=" + why);
            if (action == "stop" && (copyHost_ >= 0 || copyMayBeRunning_))
            {
                copyIdleArmed_ = true;
                copyIdleSince_ = now;
            }
            return;
        }
        copyWakeProc_ = std::move(proc);
        copyWakeAction_ = action;
        copyWakeStartedAt_ = now;
        copyWakeTerminated_ = false;
        copyWakeKilled_ = false;
        if (action != "enforce")
        {
            log("copy wake: running %s %s", cfg_.copyWake.c_str(), action.c_str());
            copyWakeDiag(action == "start" ? "event=copy_wake" : "event=copy_sleep");
        }
    }

    void Server::tickCopyWake()
    {
        if (cfg_.copyWake.empty() || !cfg_.world)
            return;
        const Clock::time_point now = Clock::now();
        if (copyWakeProc_)
        {
            if (copyWakeProc_->running())
            {
                // non-blocking timeout escalation: SIGTERM first, then SIGKILL 1 s later, reaped via running() without stalling poll()
                if (!copyWakeTerminated_)
                {
                    if (cfg_.copyWakeTimeoutMs > 0 && now - copyWakeStartedAt_ >= std::chrono::milliseconds(cfg_.copyWakeTimeoutMs))
                    {
                        copyWakeProc_->terminate();
                        copyWakeTerminated_ = true;
                        copyWakeKillAt_ = now + std::chrono::milliseconds(1000);
                    }
                }
                else if (!copyWakeKilled_ && now >= copyWakeKillAt_)
                {
                    copyWakeProc_->killNow();
                    copyWakeKilled_ = true;
                }
                return;
            }
            const bool timedOut = copyWakeTerminated_;
            const int st = copyWakeProc_->exitStatus();
            const std::string out = copyWakeProc_->output();
            const std::string action = copyWakeAction_;
            copyWakeProc_.reset();
            copyWakeAction_.clear();
            copyWakeTerminated_ = false;
            copyWakeKilled_ = false;
            if (timedOut)
            {
                log("copy wake: %s %s timed out after %d ms", cfg_.copyWake.c_str(), action.c_str(), cfg_.copyWakeTimeoutMs);
                const char *ev = action == "start" ? "copy_wake_failed" : action == "stop" ? "copy_sleep_failed" : "copy_enforce_failed";
                copyWakeDiag(std::string("event=") + ev + " why=timeout");
                if (action == "start")
                    copyMayBeRunning_ = true;
                else if (action == "stop" && (copyHost_ >= 0 || copyMayBeRunning_))
                {
                    copyIdleArmed_ = true;
                    copyIdleSince_ = now;
                }
            }
            else if (st == 0)
            {
                if (action == "enforce")
                {
                    copyBudgetExhausted_ = false;
                    checkCopyBudget(out);
                }
                else
                {
                    log("copy wake: %s %s ok", cfg_.copyWake.c_str(), action.c_str());
                    copyWakeDiag(action == "start" ? "event=copy_wake_ok" : "event=copy_sleep_ok");
                    if (action == "start")
                    {
                        copyMayBeRunning_ = true;
                        copyBudgetExhausted_ = false;
                        copyBudgetCheckedAt_ = now;
                    }
                    else
                    {
                        copyMayBeRunning_ = false;
                        if (copyHost_ >= 0 && !copyWanted(now))
                        {
                            copyIdleArmed_ = true;
                            copyIdleSince_ = now;
                        }
                    }
                }
            }
            else
            {
                const std::string why = sanitizeWakeWhy(out, st);
                const bool budgetHit = why.rfind("budget-exhausted", 0) == 0;
                if (action == "enforce")
                {
                    if (budgetHit)
                    {
                        copyBudgetExhausted_ = true;
                        copyWakeLastAt_ = now;
                        copyWakeEver_ = true;
                        copyMayBeRunning_ = false;
                        log("copy wake: monthly budget exhausted, stopping copy VM (%s)", why.c_str());
                        copyWakeDiag("event=copy_budget_exhausted why=" + why);
                    }
                    else
                    {
                        log("copy wake: %s enforce failed (status %d): %s", cfg_.copyWake.c_str(), st, why.c_str());
                        copyWakeDiag("event=copy_enforce_failed why=" + why);
                    }
                }
                else
                {
                    if (action == "start" && budgetHit)
                        copyBudgetExhausted_ = true;
                    log("copy wake: %s %s failed (status %d): %s", cfg_.copyWake.c_str(), action.c_str(), st, why.c_str());
                    copyWakeDiag(std::string("event=") + (action == "start" ? "copy_wake_failed" : "copy_sleep_failed") + " why=" + why);
                    if (action == "stop" && (copyHost_ >= 0 || copyMayBeRunning_))
                    {
                        copyIdleArmed_ = true;
                        copyIdleSince_ = now;
                    }
                }
            }
        }
        if ((copyHost_ >= 0 || copyMayBeRunning_) && cfg_.copyBudgetCheckMs > 0 &&
            now - copyBudgetCheckedAt_ >= std::chrono::milliseconds(cfg_.copyBudgetCheckMs))
        {
            launchCopyWake("enforce");
            return;
        }
        if (copyWanted(now))
        {
            copyIdleArmed_ = false;
            const int waitMs = copyBudgetExhausted_ ? cfg_.copyBudgetBackoffMs : cfg_.copyWakeCooldownMs;
            if (copyHost_ < 0 && (!copyWakeEver_ || now - copyWakeLastAt_ >= std::chrono::milliseconds(waitMs)))
                launchCopyWake("start");
        }
        else
        {
            if (!copyIdleArmed_ && (copyHost_ >= 0 || copyMayBeRunning_))
            {
                // the play just stopped: the sleep counts from its last real input (nobody has played since this server started: from now)
                copyIdleArmed_ = true;
                copyIdleSince_ = worldPlayedAt_ == Clock::time_point{} ? now : worldPlayedAt_;
            }
            if (copyIdleArmed_ && now - copyIdleSince_ >= std::chrono::milliseconds(cfg_.copyIdleSleepMs))
                launchCopyWake("stop");
        }
    }

    // the big-map list is the world's: a lobby of its own always plays a city's stock version
    bool Server::bigMapFight(const Lobby &l) const { return l.world && wotm::worldstages::isBigMap(bigMapList_, l.stage); }
    bool Server::copyCanStart() const { return cfg_.simStart || !cfg_.simExe.empty() || copyHost_ >= 0; }

    bool Server::thinPlayerFor(const Match &m, const Conn &c, size_t seat, bool midFight, bool bigMap) const
    {
        // a device that only draws, or one that runs the game and joins a fight in progress on the stream first (on a big map, at the
        // start too, when a copy can start to draw it: it stays on the stream; with none, as off a big map, it keeps its game)
        // (not while the copy is late: its stream stalls, so a joiner that runs the game joins with a member's state)
        const bool streamFirst = (midFight || (bigMap && copyCanStart())) && c.promote && c.wire >= proto::kWireStreamFirst &&
                                 !(midFight && m.refereeLate);
        return (c.thin || streamFirst) && c.wire >= proto::kWireThinPlayer && cfg_.thinStream && m.clock.on && cfg_.spectateDelayMs == 0 &&
               seat < static_cast<size_t>(c.wire >= proto::kWireWideSeats ? proto::kSceneSeats : proto::kSceneSeatsByte) &&
               (seat < static_cast<size_t>(proto::kMaxPlayers) || c.wire >= proto::kWireSeatsPast16) &&   // a seat past 16: one that knows them
               (!midFight || refereeOf(m));
    }

    void Server::dropThinPlayers(Match &m, const std::string &why, bool keepGames)
    {
        for (size_t si = 0; si < m.slots.size(); ++si)
        {
            Slot &s = m.slots[si];
            if (!s.thin || (s.gone && !s.joiner) || (keepGames && s.promote))
                continue;
            if (s.peer)
                refuse(s.peer, why);
            dropSlot(m, static_cast<int>(si), false);   // never a re-judge from here: the hash check may be the caller
        }
    }

    bool Server::thinFor(const Lobby &l, const Match &m, const Conn &c) const
    {
        // not where spectators see the past (spectateDelayMs, against ghosting): the drawing is live
        if (!c.thin || c.wire < proto::kWireThin || !cfg_.thinStream || cfg_.spectateDelayMs > 0 || !l.world || !refereeOf(m))
            return false;
        return std::count_if(m.watchers.begin(), m.watchers.end(), [](const Slot &w) { return w.thin && !w.gone; }) < cfg_.thinSpectators;
    }

    // a seat's newest frame of drawing this many of the copy's frames behind seat 0's is stale: the copy stopped drawing that seat
    constexpr uint32_t kSceneStale = 15;

    void Server::sendScenes(Match &m)
    {
        // the copy draws every seat a thin spectator follows (and seat 0's always): told again when that changes or another copy referees
        uint32_t seats = 0;
        for (const std::vector<Slot> *list : {&m.watchers, &m.slots})
            for (const Slot &w : *list)
                if (w.thin && !w.gone)
                    seats |= 1u << w.sceneSeat;
        // (a copy below kWireWideSeats reads the first byte alone and refuses the rest: it is told seats 1 to 8 only)
        if (Slot *r = refereeOf(m); r && r->peer && (seats != m.sceneSeats || m.referee != m.sceneSeatsTo || r->wire != m.sceneSeatsWire))
        {
            const uint32_t told = r->wire >= proto::kWireWideSeats ? seats : seats & ((1u << proto::kSceneSeatsByte) - 1u);
            send(r->peer, proto::kControl, proto::encode(proto::SceneSeats{told}), true);
            m.sceneSeats = seats, m.sceneSeatsTo = m.referee, m.sceneSeatsWire = r->wire;
        }
        for (size_t seat = 1; seat < proto::kMaxSeats; ++seat)   // a seat nobody follows any more: its frames go
            if (!((seats >> seat) & 1u) && m.scene[seat])
                m.scene[seat].reset(), m.sceneFrame[seat] = kNoFrame, m.sceneIn[seat] = {};
        for (Slot &w : m.watchers)
            sendScene(m, w);
        for (Slot &s : m.slots)
            sendScene(m, s);
    }

    void Server::sendScene(Match &m, Slot &w)
    {
        if (!w.thin || !w.peer || w.gone || w.sceneHeld)
            return;
        // a frame on its way is finished first; then the newest of its seat while that seat's keep up with seat 0's (seat 0's until the
        // copy draws that one, and when it stops: a view it no longer has), if newer than the last it got, packed against the one before
        // of the same seat (a new seat's first frame goes alone)
        const bool fresh = m.scene[w.sceneSeat] && (m.sceneFrame[0] == kNoFrame || m.sceneFrame[w.sceneSeat] + kSceneStale >= m.sceneFrame[0]);
        const uint8_t seat = fresh ? w.sceneSeat : 0;
        const uint32_t newest = m.sceneFrame[seat];
        // --thin-pace: only while the frames already on their way to it are not late (a slow link gets fewer frames, not older ones), and
        // now and then only once they are all read, with a ping before the next (its base round trip, on an empty line: SendLag::next)
        const bool paced = cfg_.thinPace && w.peer.ws;
        const SendLag::Next next = paced ? w.peer.ws->link->nextFrame(static_cast<uint64_t>(cfg_.thinPaceLateMs) * 1000u) : SendLag::Next::Send;
        if (w.scenePart >= w.sceneOut.size() && m.scene[seat] && (w.sceneFrame == kNoFrame || newest > w.sceneFrame) &&
            next != SendLag::Next::Hold)
        {
            if (next == SendLag::Next::PingFirst)
                w.peer.ws->link->pacePing(true);
            if (!w.scenePack || w.packSeat != seat)
                w.scenePack = std::make_shared<scenezip::Packer>(), w.packSeat = seat;
            std::vector<uint8_t> packed;
            w.sceneOut.clear(), w.scenePart = 0, w.sceneFrame = newest;
            if (w.scenePack->pack(newest, *m.scene[seat], packed))
                for (const proto::ScenePart &p : proto::splitScene(newest, packed, seat))
                    w.sceneOut.push_back(proto::encode(p));
        }
        // a part only once the connection took the one before: a WebSocket may hold LineSocket::kMaxQueued at most, and a frame can be
        // bigger
        while (w.scenePart < w.sceneOut.size() && caughtUp(w.peer))
        {
            send(w.peer, proto::kControl, w.sceneOut[w.scenePart++], true);
            if (paced && w.scenePart == w.sceneOut.size())   // its pong comes back once the other end has read the frame
                w.peer.ws->link->pacePing();
        }
    }

    Server::Slot *Server::refereeOf(Match &m) { return const_cast<Slot *>(std::as_const(*this).refereeOf(std::as_const(m))); }
    const Server::Slot *Server::refereeOf(const Match &m) const
    {
        if (m.referee < 0 || static_cast<size_t>(m.referee) >= m.watchers.size())
            return nullptr;
        const Slot &s = m.watchers[static_cast<size_t>(m.referee)];
        return s.referee && !s.gone ? &s : nullptr;
    }

    void Server::refereeLate(Match &m, uint32_t frame)
    {
        m.refereeLate = true;
        m.refereeLateSince = Clock::now();
        m.refereeWaits.clear();
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        log("lobby %s: the server's copy is late (no hash of frame %u within %d ms of the players'): the frames are judged without it, it "
            "keeps drawing", l.code.c_str(), frame, cfg_.copyBehindMs);
        diagEvent(l, "event=sim_late frame=" + std::to_string(frame));
    }

    void Server::dropReferee(Match &m, const std::string &why, uint32_t desyncFrame)
    {
        if (m.referee >= 0)
            dropWatcher(m, static_cast<size_t>(m.referee), why, desyncFrame);
    }

    void Server::dropCopy(Match &m, const std::string &why)
    {
        dropReferee(m, why);
        for (size_t wi = 0; wi < m.watchers.size(); ++wi)   // one started mid-fight is a late copy until it referees
            if (m.watchers[wi].lateCopy && !m.watchers[wi].gone)
                dropWatcher(m, wi, why);
    }

    void Server::copyNotComingBack(Match &m)
    {
        // as a copy that left with no restart (dropWatcher): with copyStallKeepsSeats a seat whose game runs has copyLostMs from the
        // first copy leaving to take over
        m.copyRestarting = false;
        if (!cfg_.copyStallKeepsSeats)
            m.copyGoneAt = {};
        else if (m.copyGoneAt == Clock::time_point{})
            m.copyGoneAt = Clock::now();
        dropThinSpectators(m, "the server could not draw this fight; watch again");
        dropThinPlayers(m, "the server could not draw this fight; join again", cfg_.copyStallKeepsSeats);
    }

    Server::Slot *Server::donorSlot(Match &m, int donor)
    {
        if (donor == kRefereeDonor)
            return refereeOf(m);
        return donor >= 0 && static_cast<size_t>(donor) < m.slots.size() ? &m.slots[static_cast<size_t>(donor)] : nullptr;
    }

    void Server::onScore(Match &m, const proto::Score &s)
    {
        if (!m.scores.empty() && (s.frame < m.scores.back().frame || (s.kills == m.scores.back().kills && s.deaths == m.scores.back().deaths)))
            return;
        if (m.scores.size() >= 65536u)   // a change is a kill or a death: far more than any fight has
            return;
        m.scores.push_back(s);
        auto list = [](const std::vector<uint16_t> &v) {
            std::string out;
            for (uint16_t n : v)
                out += (out.empty() ? "" : ",") + std::to_string(n);
            return out.empty() ? std::string("-") : out;
        };
        diagEvent(lobbies_[static_cast<size_t>(m.lobby)],
                  "event=score frame=" + std::to_string(s.frame) + " kills=" + list(s.kills) + " deaths=" + list(s.deaths));
    }

    bool Server::scoreOf(const Match &m, size_t slot, uint32_t from, uint32_t end, int &kills, int &deaths)
    {
        // the copy's last report from a frame before `f` (null: none yet, nothing counted)
        auto before = [&](uint32_t f) -> const proto::Score * {
            const auto at = std::lower_bound(m.scores.begin(), m.scores.end(), f, [](const proto::Score &s, uint32_t frame) { return s.frame < frame; });
            return at == m.scores.begin() ? nullptr : &*std::prev(at);
        };
        if (m.scores.empty())
            return false;
        const proto::Score *last = end == kNoFrame ? &m.scores.back() : before(end), *first = from == 0u ? nullptr : before(from);
        auto count = [&](const proto::Score *s, bool ofKills) {
            const std::vector<uint16_t> *v = s ? (ofKills ? &s->kills : &s->deaths) : nullptr;
            return v && slot < v->size() ? static_cast<int>((*v)[slot]) : 0;
        };
        kills = count(last, true) - count(first, true);
        deaths = count(last, false) - count(first, false);
        return true;
    }

    void Server::retireCopy(Match &m, int askAfterMs)
    {
        if (!m.copy)
            return;
        if (m.copy->running())
        {
            const Clock::time_point askAt = Clock::now() + std::chrono::milliseconds(askAfterMs);
            retiring_.push_back({std::move(m.copy), askAt, askAt + std::chrono::milliseconds(kCopyGraceMs), false,
                                 lobbies_[static_cast<size_t>(m.lobby)].code});
            if (askAfterMs <= 0)
            {
                retiring_.back().process->terminate();
                retiring_.back().asked = true;
            }
        }
        else
            log("lobby %s: the server's copy of the fight ended (exit status %d)", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), m.copy->exitStatus());
        m.copy.reset();
    }

    void Server::tickCopies()
    {
        const Clock::time_point now = Clock::now();
        for (Lobby &l : lobbies_)   // frames left to judge by a copy that left, or waiting on it past copyBehindMs with no hash arriving
            if (l.match && (l.match->rejudge || (!l.match->refereeWaits.empty() &&
                                                  now - l.match->refereeWaits.begin()->second > std::chrono::milliseconds(cfg_.copyBehindMs))))
            {
                l.match->rejudge = false;
                checkHashes(*l.match);
            }
        // a state that waited for the late copy: the copy caught up (it sends it) or left. Gone, nobody can send it and the copy that said
        // those members differ is out: they play on with their own state, members as before
        for (Lobby &l : lobbies_)
            if (l.match && l.match->transferWaitsForCopy && (!l.match->refereeLate || !refereeOf(*l.match)))
            {
                Match &m = *l.match;
                m.transferWaitsForCopy = false;
                if (refereeOf(m))
                {
                    if (!m.transfer.active)
                        beginTransfer(m);
                    continue;
                }
                for (Slot &s : m.slots)
                    if (s.repairing && !s.gone)
                    {
                        s.joiner = s.repairing = false;
                        s.hasState = true;
                        s.loadBy = {};
                        s.checkFrom = 0;
                        s.hashFrom = s.lastHash + 1u;
                        log("lobby %s: the server's copy left before it could repair %s: it plays on with its own state", l.code.c_str(), s.name.c_str());
                    }
            }
        for (Lobby &l : lobbies_)   // a copy whose process ended in the middle of its fight is out of it at once
            if (l.match && l.match->copy && !l.match->copy->running())
            {
                const int status = l.match->copy->exitStatus();
                const std::string how = status == copyhost::kHostGone ? "host-gone" : std::to_string(status);
                log("lobby %s: the server's copy of the fight ended (exit status %s)", l.code.c_str(), how.c_str());
                diagEvent(l, "event=sim_exit status=" + how);
                l.match->copy.reset();
                dropCopy(*l.match, "exited (exit status " + how + ")");
            }
        for (Lobby &l : lobbies_)   // ServerConfig::copyRestart: a copy that left starts again, from a member's state
            if (l.match && l.match->copyRestartDue)
            {
                Match &m = *l.match;
                m.copyRestartDue = false;
                ++m.copyRestarts;
                log("lobby %s: the server's copy of the fight starts again (%d of %d); its thin seats wait for its drawing", l.code.c_str(),
                    m.copyRestarts, kCopyRestarts);
                diagEvent(l, "event=sim_restart restarts=" + std::to_string(m.copyRestarts));
                if (!startCopy(l, m, true) && m.copyRestarting)   // (one that failed to start let them go already; this is any other way)
                    copyNotComingBack(m);
            }
        for (auto it = retiring_.begin(); it != retiring_.end();)
        {
            if (!it->asked && now >= it->askAt)
            {
                it->process->terminate();
                it->asked = true;
                it->killAt = now + std::chrono::milliseconds(kCopyGraceMs);
            }
            if (it->asked && !it->killed && it->process->running() && now >= it->killAt)   // one SIGKILL (one COPY KILL), not one a tick
            {
                it->process->stop(0);
                it->killed = true;
                it->giveUpAt = now + std::chrono::milliseconds(cfg_.copyKillWaitMs);
            }
            if (it->killed && it->process->running() && now >= it->giveUpAt)   // its host never said it ended
            {
                log("lobby %s: the server's copy of the fight was killed %d ms ago and its host never said it ended: given up",
                    it->lobby.c_str(), cfg_.copyKillWaitMs);
                for (const Lobby &l : lobbies_)
                    if (l.code == it->lobby)
                        diagEvent(l, "event=sim_abandoned");
                it = retiring_.erase(it);
                continue;
            }
            if (it->process->running())
            {
                ++it;
                continue;
            }
            log("lobby %s: the server's copy of the fight ended (exit status %d)", it->lobby.c_str(), it->process->exitStatus());
            it = retiring_.erase(it);
        }
        for (auto it = remoteCopies_.begin(); it != remoteCopies_.end();)   // a copy given up is in no match and in no retiring list
            it = it->second.use_count() == 1 ? remoteCopies_.erase(it) : std::next(it);
        tickCopyHost();
    }

    std::string Server::matchLine(const Lobby &l, const Match &m, size_t seat, const std::string &token) const
    {
        std::vector<std::string> names;
        for (const Slot &s : m.slots)
            names.push_back(s.name);
        return "MATCH lobby=" + l.code + " players=" + std::to_string(m.slots.size()) + " stage=" + l.stage + " wins=" + std::to_string(l.wins) +
               " mods=" + l.mods + " monsters=" + join(m.monsters, ",") + " names=" + join(names, ",") + " seed=" + std::to_string(m.seed) +
               " step=" + std::to_string(m.step) + (m.dropIn ? " bots=" + m.bots : "") + (m.parked ? " park=" + std::to_string(m.gamePlayers) : "") +
               (m.clock.on ? " clock=1 rbk=" + std::to_string(cfg_.rollbackDefer) : "") +
               // the stage's big-map version (Match::bigMap): the page loads its 128 MB build and the game arms the gate (WOTM_BIGMAP)
               (m.bigMap ? " bigmap=1" : "") +
               // monsters past 16 (ServerConfig::worldBigMapMonsters): the game forms the fight on the past-16 tables (WOTM_PAST16)
               (m.past16 ? " past16=1" : "") +
               " you=" + std::to_string(seat) +
               " token=" + token + " port=" + std::to_string(cfg_.port);
    }

    // ---- match ----

    bool Server::caughtUp(PeerRef peer) const
    {
        if (peer.ws)
            return peer.ws->link->open() && peer.ws->link->queued() == 0;
        return peer.enet && enet_list_empty(&peer.enet->outgoingSendReliableCommands);
    }

    void Server::send(PeerRef peer, uint8_t channel, const std::vector<uint8_t> &data, bool reliable)
    {
        if (!peer)
            return;
        if (peer.ws)
        {
            // WebSocket is reliable and ordered: one binary message per packet, the channel in front
            std::vector<uint8_t> packet;
            packet.reserve(data.size() + 1);
            packet.push_back(channel);
            packet.insert(packet.end(), data.begin(), data.end());
            peer.ws->link->sendPacket(packet);
            return;
        }
        // the test's packet loss: only ENet loses packets (a WebSocket is sent each input once)
        if (!reliable && cfg_.dropInputPercent > 0 && static_cast<int>(rng_() % 100u) < cfg_.dropInputPercent)
            return;
        ENetPacket *p = enet_packet_create(data.data(), data.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
        enet_peer_send(peer.enet, channel, p);
    }

    void *&Server::dataOf(PeerRef peer) { return peer.enet ? peer.enet->data : peer.ws->data; }

    uint32_t Server::rttHighOf(PeerRef peer) const
    {
        const uint32_t rtt = peer.enet ? peer.enet->roundTripTime + 2u * peer.enet->roundTripTimeVariance : peer.ws->link->rttMs();
        return rtt + testRttOf(peer);
    }

    uint32_t Server::rttOf(PeerRef peer) const
    {
        return (peer.enet ? peer.enet->roundTripTime : peer.ws->link->rttMs()) + testRttOf(peer);
    }

    uint32_t Server::testRttOf(PeerRef peer) const
    {
        const int seat = testRttSeat_.load();
        if (seat < 0)
            return testRttMs_.load();
        const uintptr_t tag = reinterpret_cast<uintptr_t>(peer.enet ? peer.enet->data : peer.ws->data);
        return tag != 0 && static_cast<int>((tag - 1) % kTagStride) == seat ? testRttMs_.load() : 0u;
    }

    // each player's round trip as the delay sees it for a rise, or with `fall` for a fall (RttWindow; 0 for a player who left: nobody
    // waits for them)
    std::vector<uint32_t> Server::rttLevels(Match &m, bool fall)
    {
        std::vector<uint32_t> out;
        for (Slot &s : m.slots)
            out.push_back(s.peer && !s.gone && !s.bot ? (fall ? s.rtt.fallLevel() : s.rtt.riseLevel()) : 0u);
        return out;
    }

    // During the match, every paceMs: tells each player their current round trip (Rtt), and once every active player has played
    // through the 1-second warmup window past stage load, samples each player's round trip into RttWindow and sends a player whose
    // delay should change its new one (Pace). Holding RttWindow until warmup finishes keeps boot/shader-compile main-thread stalls
    // from poisoning delay at match start.
    void Server::pace(Match &m, const Lobby &l)
    {
        const Clock::time_point now = Clock::now();
        if (cfg_.forcedDelay || now - m.lastPace < std::chrono::milliseconds(cfg_.paceMs))
            return;
        m.lastPace = now;
        for (Slot &s : m.slots)
            if (s.peer && !s.gone)
                send(s.peer, proto::kControl, proto::encode(proto::Rtt{rttOf(s.peer)}), true);
        if (!m.paceWarmedUp)
        {
            const uint32_t warmupFrames = static_cast<uint32_t>(60 / std::max(1, m.step));
            const uint32_t readyFrame = m.delay + warmupFrames;
            // with ServerConfig::clockOwnStart on the clock, each member's own first second is enough for its own delay
            const bool ownStart = cfg_.clockOwnStart && m.clock.on;
            bool anyActive = false, allReady = true;
            for (size_t i = 0; i < m.slots.size(); ++i)
            {
                if (!m.slots[i].peer || m.slots[i].gone || (m.clock.on && m.slots[i].bot))
                    continue;
                anyActive = true;
                // on the clock every seat is sealed whether its member sent anything: what it sent counts
                const bool ready = ownAck(m, i) >= readyFrame;
                m.slots[i].warmedUp = m.slots[i].warmedUp || (ownStart && ready);
                allReady = allReady && ready;
            }
            if (anyActive && allReady)
                m.paceWarmedUp = true;
            else if (!ownStart)
                return;
        }
        // a round trip measured while the connection carries a state transfer, or soon after, is our own bytes' (RttGate): left out.
        // The gate hears of a browser's pongs; an ENet peer is not gated (ENet times each command from when it goes out, and its
        // window bounds what is in flight, so our queued state does not stretch its round trip the way it does a WebSocket ping)
        const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            Slot &s = m.slots[i];
            if (!s.peer || s.gone)
                continue;
            const uint32_t high = rttHighOf(s.peer);
            if (carriesTransfer(m, i))
                s.rttGate.carried(nowMs);
            if (s.peer.ws && s.peer.ws->link->pongs() != s.pongsSeen)
            {
                s.pongsSeen = s.peer.ws->link->pongs();
                s.rttGate.pong(static_cast<int64_t>(s.peer.ws->link->lastPongSentUs() / 1000u), nowMs);
            }
            const bool counts = !s.peer.ws || s.rttGate.counts();
            if (m.paceWarmedUp || s.warmedUp)
            {
                if (counts)
                    s.rtt.add(high);
                s.stats.addRtt(rttOf(s.peer));
            }
        }
        const std::vector<uint32_t> levels = rttLevels(m), fallLevels = rttLevels(m, true);
        const double frame = proto::frameMs(m.step);
        if (m.clock.on)   // each member's delay from its own round trip and window, corrected by how early its proposals come
        {
            for (size_t i = 0; i < m.slots.size(); ++i)
            {
                Slot &s = m.slots[i];
                if (!s.peer || s.gone || !(m.paceWarmedUp || s.warmedUp))
                    continue;
                clock::DelayAdvice &advice = m.clock.advice[i];
                const uint32_t d = m.clock.moving   // before the frames move no proposal is early or late
                                       ? advice.update(s.rtt.riseLevel(), s.rtt.fallLevel(), s.budget, frame, m.clock.slack[i], now)
                                       : advice.update(s.rtt.riseLevel(), s.rtt.fallLevel(), s.budget, frame, 0);
                if (d == s.advised)
                    continue;
                log("lobby %s: %s's delay %u -> %u frame(s) (own round trip %u ms, window %u: %u, slack %+d)", l.code.c_str(), s.name.c_str(),
                    s.advised, d, s.rtt.riseLevel(), s.budget, advice.own(), advice.bias());
                diagEvent(l, "event=delay player=" + s.name + " from=" + std::to_string(s.advised) + " to=" + std::to_string(d) +
                                 " rtt_level_ms=" + std::to_string(s.rtt.riseLevel()) + " window=" + std::to_string(s.budget) +
                                 " slack=" + std::to_string(advice.bias()) + " clock=1");
                s.advised = d;
                m.clock.pace[i].restart(now);   // its lag by the new delay reads off until the member gets there
                m.clock.rate[i].restart();
                s.stats.addDelay(d);
                send(s.peer, proto::kControl, proto::encode(proto::Pace{d}), true);
            }
            return;
        }
        std::vector<uint32_t> budgets;
        std::vector<bool> active;
        for (const Slot &s : m.slots)
        {
            budgets.push_back(s.budget);
            active.push_back(s.peer && !s.gone && !s.bot);
        }
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            Slot &s = m.slots[i];
            if (s.bot && s.peer && !s.gone)   // a joiner not yet seated: its own delay counts its round trip, nobody else's does
            {
                std::vector<uint32_t> own = levels, ownFall = fallLevels;
                own[i] = s.rtt.riseLevel(), ownFall[i] = s.rtt.fallLevel();
                s.path = proto::adviseDelay(s.path, own, ownFall, i, frame);
            }
            else
                s.path = proto::adviseDelay(s.path, levels, fallLevels, i, frame);
            const uint32_t cut = proto::delayCut(budgets, active, i), d = proto::cutDelay(s.path, cut);
            if (!s.peer || s.gone || d == s.advised)
                continue;
            log("lobby %s: %s's delay %u -> %u frame(s) (round trip the delay covers: %u ms, rollback cut %u)", l.code.c_str(), s.name.c_str(),
                s.advised, d, levels[i], cut);
            diagEvent(l, "event=delay player=" + s.name + " from=" + std::to_string(s.advised) + " to=" + std::to_string(d) +
                             " rtt_level_ms=" + std::to_string(levels[i]) + " cut=" + std::to_string(cut));
            s.advised = d;
            s.stats.addDelay(d);
            send(s.peer, proto::kControl, proto::encode(proto::Pace{d}), true);
        }
    }

    Server::Match *Server::matchOf(PeerRef peer, int &slot)
    {
        const uintptr_t tag = reinterpret_cast<uintptr_t>(dataOf(peer));
        if (tag == 0)
            return nullptr;
        const int li = static_cast<int>((tag - 1) / kTagStride);
        slot = static_cast<int>((tag - 1) % kTagStride);
        if (li >= static_cast<int>(lobbies_.size()) || !lobbies_[static_cast<size_t>(li)].match)
            return nullptr;
        Match *m = lobbies_[static_cast<size_t>(li)].match.get();
        const Slot *r = receiverOf(*m, slot);
        return r && r->peer == peer ? m : nullptr;
    }

    void Server::serviceEnet(int ms)
    {
        ENetEvent ev;
        int wait = ms;
        while (enet_host_service(host_, &ev, static_cast<enet_uint32>(wait)) > 0)
        {
            wait = 0;
            switch (ev.type)
            {
            case ENET_EVENT_TYPE_CONNECT:
                ev.peer->data = nullptr;
                enet_peer_ping_interval(ev.peer, 100);
                break;
            case ENET_EVENT_TYPE_RECEIVE:
            {
                const std::vector<uint8_t> data(ev.packet->data, ev.packet->data + ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
                onReceive(PeerRef{ev.peer, nullptr}, data);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT:
                onDisconnect(PeerRef{ev.peer, nullptr});
                break;
            default:
                break;
            }
        }
    }

    void Server::onReceive(PeerRef peer, const std::vector<uint8_t> &data)
    {
        int si = 0;
        Match *m = matchOf(peer, si);
        Slot *r = m ? receiverOf(*m, si) : nullptr;
        if (m && (!r || r->gone))
            return;   // out of the match but still connected (taken out): nothing it sends is heard, a Join included
        if (r && proto::typeOf(data) == proto::Type::StepSeen)   // (#124) it has the Step: the inputs past the hold go to it
        {
            proto::StepSeen seen;
            if (proto::decode(data, seen) && seen.frame == m->clock.stepFrom && m->clock.stepFrom != kNoFrame)
                r->stepSeen = r->dirty = true;
            return;
        }
        if (r && r->watcher)
        {
            // a spectator: its acks (what it has, so the server sends on and keeps nothing it already got) and its hashes, checked
            // against the room's and never part of them; whatever else it sends (inputs, Window, Away, Ready, state parts) is ignored
            const proto::Type t = proto::typeOf(data);
            if (t == proto::Type::Input && m->started)
            {
                proto::Input in;
                if (!proto::decode(data, in))
                    return;
                bool acked = false;
                for (size_t q = 0; q < in.acks.size() && q < r->need.size(); ++q)
                    if (in.acks[q] > r->need[q])
                        r->need[q] = in.acks[q], acked = true;
                r->lastInput = Clock::now();
                if (acked)   // its acks moved on: the next inputs go at once (one that brings nothing is not answered: see the seats' Input)
                    r->dirty = true;
            }
            else if (t == proto::Type::Hash && m->started)
            {
                proto::Hash h;
                if (!proto::decode(data, h))
                    return;
                // a hash for a frame no input reached yet, or one older than its last, is no game's: dropped before it costs a walk
                if (h.frame >= m->inputs.firstMissing() || (r->lastHash != 0 && h.frame <= r->lastHash))
                    return;
                r->lastHash = h.frame;
                if (r->referee)   // the server's own copy: its hash is the referee's (checkHashes)
                {
                    // a late copy: its hash of a frame judged without it is checked against the room's; one of a frame near the newest
                    // judged (kCopyCaughtUpFrames, as a copy started mid-fight) or not judged yet means it caught up: it referees again
                    if (m->refereeLate)
                    {
                        const Lobby &l = lobbies_[static_cast<size_t>(m->lobby)];
                        const bool judged = !m->agreed.empty() && h.frame <= m->agreed.rbegin()->first;
                        if (judged)
                        {
                            const auto room = m->agreed.find(h.frame);
                            if (room != m->agreed.end() && room->second != h.hash)
                            {
                                // two members or more held the room's hash: the copy is the one wrong. One alone is not corroborated:
                                // the copy refereed the room before it was late, so its state stands and that member's is the one out
                                const auto held = m->lateHolders.find(h.frame);
                                if (held == m->lateHolders.end() || held->second.size() >= 2u)
                                    return dropReferee(*m, "its state differs from the fight's (frame " + std::to_string(h.frame) + ")", h.frame);
                                room->second = h.hash;
                                for (const int si : held->second)   // (one being repaired already gets the copy's state)
                                    if (!m->slots[static_cast<size_t>(si)].gone && !m->slots[static_cast<size_t>(si)].repairing)
                                    {
                                        log("lobby %s: the server's copy, back from late, differs from %s alone on frame %u: the copy's state stands",
                                            l.code.c_str(), m->slots[static_cast<size_t>(si)].name.c_str(), h.frame);
                                        diagEvent(l, "event=sim_upheld frame=" + std::to_string(h.frame) + " player=" + m->slots[static_cast<size_t>(si)].name);
                                        takeOutOnDesync(*m, si, h.frame, "");
                                    }
                            }
                            if (h.frame + kCopyCaughtUpFrames < m->agreed.rbegin()->first)
                                return;
                        }
                        m->refereeLate = false;
                        log("lobby %s: the server's copy caught up: it referees again from frame %u", l.code.c_str(), h.frame);
                        diagEvent(l, "event=sim_caught_up frame=" + std::to_string(h.frame));
                        if (judged)
                            return;
                    }
                    // no member to agree with (bots and thin players only): the copy's hash is the fight's, which a joiner is checked by
                    if (std::none_of(m->slots.begin(), m->slots.end(), [](const Slot &o) { return !o.gone && !o.bot && !o.thin && !o.joiner; }))
                    {
                        m->agreed[h.frame] = h.hash;
                        if (m->agreed.size() > 512u)
                            m->agreed.erase(m->agreed.begin());
                    }
                    if (m->refereeHashes.size() < 1024u)
                        m->refereeHashes[h.frame] = Match::SlotHash{h.hash, std::move(h.blocks)};
                    checkHashes(*m);
                    return;
                }
                if (r->joinerHashes.size() < 256u)
                    r->joinerHashes[h.frame] = h.hash;
                checkWatcher(*m, static_cast<size_t>(si - kWatcherTag));
            }
            else if (t == proto::Type::SnapshotPart && r->referee && m->started)   // the copy is the first donor
            {
                proto::SnapshotPart part;
                if (proto::decode(data, part))
                    onSnapshotPart(*m, kRefereeDonor, part);
            }
            else if (t == proto::Type::Score && r->referee && !r->memberState)   // the only kills and deaths the server hears
            {
                proto::Score s;
                if (proto::decode(data, s))
                    onScore(*m, s);
            }
            else if (t == proto::Type::ScenePart && r->referee && cfg_.thinStream &&
                     (std::any_of(m->watchers.begin(), m->watchers.end(), [](const Slot &w) { return w.thin && !w.gone; }) ||
                      std::any_of(m->slots.begin(), m->slots.end(), [](const Slot &w) { return w.thin && !w.gone; })))
            {   // the copy's drawing, put together only while some thin spectator or thin player is there
                proto::ScenePart part;
                std::vector<uint8_t> bytes;
                uint32_t frame = 0;
                if (proto::decode(data, part) && m->sceneIn[part.seat].add(part) && m->sceneIn[part.seat].take(frame, bytes))
                {
                    m->sceneFrame[part.seat] = frame + m->sceneBase;
                    m->sceneTop = std::max(m->sceneTop, m->sceneFrame[part.seat]);
                    m->scene[part.seat] = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
                }
            }
            else if (t == proto::Type::WireLevel)   // the copy's: whether it reads SceneSeats past the first byte
            {
                proto::WireLevel w;
                if (proto::decode(data, w))
                    r->wire = w.level;
            }
            else if (t == proto::Type::SceneSeat && r->thin)   // the seat a thin spectator follows (sendScenes tells the copy)
            {
                proto::SceneSeat s;
                if (proto::decode(data, s) && s.seat < m->slots.size() && !(m->parked && m->slots[s.seat].bot))   // a seat the fight has, not parked
                    r->sceneSeat = s.seat;
            }
            return;
        }
        switch (proto::typeOf(data))
        {
        case proto::Type::Join:
        {
            proto::Join j;
            if (proto::decode(data, j))
                onJoin(peer, j);
            break;
        }
        case proto::Type::Input:
        {
            proto::Input in;
            if (!m || !m->started || !proto::decode(data, in))
                break;
            Slot &s = m->slots[static_cast<size_t>(si)];
            const Clock::time_point arrived = Clock::now();
            if (s.lastInput != Clock::time_point{})
            {
                const double gap = std::chrono::duration<double, std::milli>(arrived - s.lastInput).count();
                s.window.gapSumMs += gap;
                s.window.gapMaxMs = std::max(s.window.gapMaxMs, gap);
            }
            s.lastInput = arrived;
            ++s.window.packets;
            notePlay(*m, s, in.own.states);
            if (!in.own.states.empty())   // its first sample: its game is at the fight and draws
                s.sceneHeld = false;
            bool acked = false;   // its acks moved on: what it has now lets the next inputs go at once
            for (size_t q = 0; q < in.acks.size() && q < s.need.size(); ++q)
                if (in.acks[q] > s.need[q])
                    s.need[q] = in.acks[q], acked = true;
            // A packet that brings nothing (no own input, its acks where they were) is not answered: answering every packet made a
            // joiner catching up and the server trade them as fast as the line went, each taking the other's for a resend. What is
            // lost is still repaired: the server resends every 16 ms while a receiver is behind, and a client resends its own
            // input until it is acknowledged, which is answered (below)
            if (m->clock.on)   // a proposal: it waits for its frame's seal
            {
                onProposals(*m, si, in.own);
                if (!in.own.states.empty() || acked)
                    s.dirty = true;   // ack it
                break;
            }
            const uint32_t before = m->inputs.nextMissing(si);
            for (size_t k = 0; k < in.own.states.size() && !s.bot; ++k)   // a joiner's seat is the bot's until its takeover
            {
                PadState state = in.own.states[k];
                state.cam = static_cast<uint16_t>(state.cam & ~PadState::kBotMark);   // only the server marks a seat as the AI's
                m->inputs.set(si, in.own.first + static_cast<uint32_t>(k), state);
            }
            if (m->inputs.nextMissing(si) != before)
                for (Slot &o : m->slots)
                    o.dirty = true;
            else if (!in.own.states.empty() || acked)
                s.dirty = true;   // ack again (its own input again: a resend because the ack was lost)
            break;
        }
        case proto::Type::Hash:
        {
            proto::Hash h;
            if (!m || !m->started || !proto::decode(data, h))
                break;
            Slot &s = m->slots[static_cast<size_t>(si)];
            // a thin player runs no game: no hash of its counts; nor does one far past the frames sealed (kHashAheadMax)
            const uint32_t sealedEnd = m->inputs.firstMissing();
            if (s.thin || (h.frame >= sealedEnd && h.frame - sealedEnd > kHashAheadMax))
                break;
            if (h.frame < s.hashFrom)   // a joiner's: checked against the room's, never part of it
            {
                if (s.checkFrom == kNoFrame || h.frame < s.checkFrom)   // a repaired member's, of its diverged state
                    break;
                s.lastHash = std::max(s.lastHash, h.frame);
                if (s.joinerHashes.size() < 256u)
                    s.joinerHashes[h.frame] = h.hash;
                checkJoiner(*m, si);
                break;
            }
            auto &v = m->hashes[h.frame];
            v.resize(m->slots.size());
            v[static_cast<size_t>(si)] = Match::SlotHash{h.hash, std::move(h.blocks)};
            checkHashes(*m);
            break;
        }
        case proto::Type::SnapshotPart:
        {
            proto::SnapshotPart part;
            if (m && m->started && proto::decode(data, part))
                onSnapshotPart(*m, si, part);
            break;
        }
        case proto::Type::Ready:
        {
            proto::Ready r;
            if (m && m->started && proto::decode(data, r))
                onReady(*m, si, r.frame);
            break;
        }
        case proto::Type::Promote:
        {
            proto::Promote r;
            if (m && m->started && proto::decode(data, r))
                onPromote(*m, si, r.frame);
            break;
        }
        case proto::Type::Repaired:
        {
            proto::Repaired r;
            if (m && m->started && proto::decode(data, r))
                onRepaired(*m, si, r.frame);
            break;
        }
        case proto::Type::Window:
        {
            proto::Window w;
            if (!m || !proto::decode(data, w) || m->slots[static_cast<size_t>(si)].budget == w.frames)
                break;
            Slot &s = m->slots[static_cast<size_t>(si)];
            log("lobby %s: %s's rollback budget %u -> %u frame(s)", lobbies_[static_cast<size_t>(m->lobby)].code.c_str(), s.name.c_str(), s.budget,
                static_cast<uint32_t>(w.frames));
            diagEvent(lobbies_[static_cast<size_t>(m->lobby)], "event=window player=" + s.name + " frames=" + std::to_string(w.frames));
            s.budget = w.frames;
            break;
        }
        case proto::Type::Away:
        {
            proto::Away a;
            if (!m || !proto::decode(data, a) || m->slots[static_cast<size_t>(si)].away == a.away)
                break;
            setAway(*m, si, a.away);
            log("lobby %s: %s's game %s", lobbies_[static_cast<size_t>(m->lobby)].code.c_str(), m->slots[static_cast<size_t>(si)].name.c_str(),
                a.away ? "went to the background" : "is back");
            diagEvent(lobbies_[static_cast<size_t>(m->lobby)], "event=away player=" + m->slots[static_cast<size_t>(si)].name + " away=" + (a.away ? "1" : "0"));
            break;
        }
        default:
            break;
        }
    }

    void Server::setAway(Match &m, int si, bool away)
    {
        m.slots[static_cast<size_t>(si)].away = away;
        proto::Away a;
        a.player = static_cast<uint8_t>(si);
        a.away = away;
        for (size_t q = 0; q < m.slots.size(); ++q)
            if (static_cast<int>(q) != si && m.slots[q].peer && !m.slots[q].gone)
                send(m.slots[q].peer, proto::kControl, proto::encode(a), true);
    }

    void Server::refuse(PeerRef peer, const std::string &why)
    {
        send(peer, proto::kControl, proto::encode(proto::Reject{why}), true);
        if (peer.enet)
            enet_peer_disconnect_later(peer.enet, 0);
        else
            peer.ws->link->closeGracefully();   // serviceWebSockets detaches immediately and drains until peer EOF or grace deadline
        log("match: rejected (%s)", why.c_str());
    }

    void Server::onJoin(PeerRef peer, const proto::Join &j)
    {
        auto reject = [&](const std::string &why) { refuse(peer, why); };
        if (j.protocol != proto::kProtocol)
            return reject("different protocol");
        if (dataOf(peer))
            return reject("this connection already holds a player");
        if (j.token.empty())   // a bot's seat has none: no token, no seat
            return reject("unknown token");
        for (size_t li = 0; li < lobbies_.size(); ++li)
        {
            Match *m = lobbies_[li].match.get();
            if (!m)
                continue;
            for (size_t wi = 0; wi < m->watchers.size(); ++wi)   // a spectator's token: no seat, Welcome with kWatcherSlot
            {
                Slot &s = m->watchers[wi];
                if (s.token != j.token)
                    continue;
                if (s.joined)
                    return reject("token already used");
                if (s.gone)   // taken out before it came (too late): its place is no more
                    return reject("you did not reach the fight in time; watch again");
                if (lobbies_[li].build != j.buildId && !lobbies_[li].build.empty())
                {
                    dropWatcher(*m, wi, "");
                    return reject("different build (" + j.buildId + " vs " + lobbies_[li].build + ")");
                }
                if (!m->config.empty() && m->config != j.configHash)
                {
                    const std::string what = confighash::mismatch(j.configHash, m->config);
                    dropWatcher(*m, wi, "");
                    return reject("game configuration differs from the fight's" + (what.empty() ? "" : ": " + what) + " (" + j.configHash + " vs " +
                                  m->config + ")");
                }
                s.joined = true;
                s.peer = peer;
                s.config = j.configHash;   // a watcher before any seat: checked once the first seat sets the fight's
                s.viaWebSocket = static_cast<bool>(peer.ws);
                if (peer.ws)
                {
                    s.via = proto::resolveVia(s.via, peer.ws->link->host(), peer.ws->link->country());
                    if (s.country.empty())
                        s.country = peer.ws->link->country();
                }
                dataOf(peer) = peerTag(static_cast<int>(li), kWatcherTag + static_cast<int>(wi));
                if (m->clock.stepFrom != kNoFrame && s.helloWire < proto::kWireStepSwitch)   // (no way in lets one through: the lobby refuses it)
                    return refuse(peer, kStepSwitchRefusal);
                send(peer, proto::kControl, proto::encode(proto::Welcome{proto::kWatcherSlot, static_cast<uint8_t>(m->slots.size())}), true);
                if (m->clock.stepFrom != kNoFrame)
                    s.stepSeen = false, send(peer, proto::kControl, proto::encode(proto::Step{m->clock.stepFrom, static_cast<uint8_t>(m->clock.stepTo)}), true);
                log("lobby %zu: %s reached the match (watching)", li, s.name.c_str());
                if (m->started)
                    attachWatcher(*m, s);
                return;
            }
            for (size_t si = 0; si < m->slots.size(); ++si)
            {
                Slot &s = m->slots[si];
                if (s.token != j.token)
                    continue;
                if (s.joined)
                    return reject("token already used");
                if (s.gone && !s.joiner && !s.bot)   // a member taken out before it came (a thin player whose copy did not start)
                    return reject("you were taken out of this fight before you reached it; join again");
                // a seat that can't play this match: refused, and remembered so the match never starts with it neutral (a joiner's
                // goes back to its bot: the fight is not its to stop)
                auto refuseSeat = [&](const std::string &why) {
                    if (s.joiner)
                        releaseSeat(*m, s);
                    else if (m->refusal.empty())
                        m->refusal = s.name + " could not join (" + why + ")";
                    reject(why);
                };
                if (lobbies_[li].build != j.buildId && !lobbies_[li].build.empty())
                    return refuseSeat("different build (" + j.buildId + " vs " + lobbies_[li].build + ")");
                if (!m->config.empty() && m->config != j.configHash)
                {
                    const std::string what = confighash::mismatch(j.configHash, m->config);
                    return refuseSeat("game configuration differs from the others" + (what.empty() ? "" : ": " + what) + " (" +
                                      j.configHash + " vs " + m->config + ")");
                }
                if (m->config.empty())
                {
                    m->config = j.configHash;
                    for (size_t wi = 0; wi < m->watchers.size(); ++wi)   // a watcher (the server's copy too) that reached the fight first
                    {
                        const Slot &w = m->watchers[wi];
                        if (w.joined && !w.gone && w.config != m->config)
                        {
                            const std::string what = confighash::mismatch(w.config, m->config);
                            dropWatcher(*m, wi, "game configuration differs from the fight's" + (what.empty() ? "" : ": " + what) + " (" + w.config +
                                                    " vs " + m->config + ")");
                        }
                    }
                }
                s.joined = true;
                s.peer = peer;
                s.viaWebSocket = static_cast<bool>(peer.ws);
                if (peer.ws)   // the match socket's own path: the lobby's may have been the direct one while this one fell back
                {
                    s.via = proto::resolveVia(s.via, peer.ws->link->host(), peer.ws->link->country());
                    if (!peer.ws->link->country().empty())   // Cloudflare's header, when the match went through it, beats what the page said
                        s.country = peer.ws->link->country();
                }
                dataOf(peer) = peerTag(static_cast<int>(li), static_cast<int>(si));
                if (m->clock.stepFrom != kNoFrame && s.helloWire < proto::kWireStepSwitch)
                    return refuse(peer, kStepSwitchRefusal);
                send(peer, proto::kControl, proto::encode(proto::Welcome{static_cast<uint8_t>(si), static_cast<uint8_t>(m->slots.size())}), true);
                if (m->clock.stepFrom != kNoFrame)
                    s.stepSeen = false, send(peer, proto::kControl, proto::encode(proto::Step{m->clock.stepFrom, static_cast<uint8_t>(m->clock.stepTo)}), true);
                log("lobby %zu: %s reached the match (player %zu)", li, s.name.c_str(), si + 1);
                if (s.joiner && m->started)
                    attachJoiner(*m, s);
                return;
            }
        }
        reject("unknown token (the match ended or it belongs to another server)");
    }

    void Server::onDisconnect(PeerRef peer)
    {
        int si = 0;
        if (Match *m = matchOf(peer, si))
        {
            if (Slot *r = receiverOf(*m, si); r && r->watcher)
            {
                r->peer = {};
                dropWatcher(*m, static_cast<size_t>(si - kWatcherTag), "");
            }
            else
            {
                m->slots[static_cast<size_t>(si)].peer = {};
                dropSlot(*m, si);
            }
        }
        dataOf(peer) = nullptr;
    }

    Server::Slot *Server::receiverOf(Match &m, int slot)
    {
        if (slot >= kWatcherTag)
            return static_cast<size_t>(slot - kWatcherTag) < m.watchers.size() ? &m.watchers[static_cast<size_t>(slot - kWatcherTag)] : nullptr;
        return slot >= 0 && static_cast<size_t>(slot) < m.slots.size() ? &m.slots[static_cast<size_t>(slot)] : nullptr;
    }

    void Server::retireWs(std::unique_ptr<WsLink> link, Clock::time_point now)
    {
        if (!link || !link->open())
            return;
        while (wsClosing_.size() >= kMaxClosingWs)
        {
            wsClosing_.front().link->close();
            wsClosing_.erase(wsClosing_.begin());
        }
        wsClosing_.push_back({std::move(link), now + std::chrono::milliseconds(cfg_.wsCloseGraceMs)});
    }

    void Server::retireTcp(LineSocket &&s, Clock::time_point now)
    {
        if (!s.open())
            return;
        auto link = std::make_unique<LineSocket>(std::move(s));   // `s` is left closed: a Conn that held it goes away as a closed one
        link->shutdownWrite();   // what waits (the refusal) goes first, then FIN; closing with bytes unread would send a reset instead
        while (tcpClosing_.size() >= kMaxClosingWs)
        {
            tcpClosing_.front().link->close();
            tcpClosing_.erase(tcpClosing_.begin());
        }
        tcpClosing_.push_back({std::move(link), now + std::chrono::milliseconds(cfg_.wsCloseGraceMs)});
    }

    void Server::drainClosingTcp()
    {
        const Clock::time_point now = Clock::now();
        for (size_t i = 0; i < tcpClosing_.size();)
        {
            LineSocket &s = *tcpClosing_[i].link;
            const bool alive = s.pump();   // (which first sends what of the refusal still waits)
            s.takeReceived();   // what the client sends meanwhile is read and thrown away
            if (!alive || !s.open() || now >= tcpClosing_[i].deadline)
            {
                s.close();
                tcpClosing_.erase(tcpClosing_.begin() + static_cast<long>(i));
                continue;
            }
            ++i;
        }
    }

    void Server::serviceWebSockets()
    {
        if (!cfg_.wsPort)
            return;
        LineSocket s;
        std::string peerIp;
        while (wsListener_.accept(s, &peerIp))
        {
            if (connections() >= static_cast<size_t>(cfg_.maxConnections))
            {
                s.close();   // no handshake yet to carry a reason
                continue;
            }
            wsPending_.push_back(std::make_unique<WsLink>(std::move(s)));
            wsPending_.back()->setPeerIp(peerIp);
        }
        for (size_t i = 0; i < wsPending_.size();)
        {
            const bool alive = wsPending_[i]->pump();
            if (!wsPending_[i]->ready())
            {
                if (alive && Clock::now() - wsPending_[i]->acceptedAt() < std::chrono::milliseconds(cfg_.handshakeMs))   // else it holds a place for nothing
                    ++i;
                else
                    wsPending_.erase(wsPending_.begin() + static_cast<long>(i));
                continue;
            }
            std::unique_ptr<WsLink> link = std::move(wsPending_[i]);
            wsPending_.erase(wsPending_.begin() + static_cast<long>(i));
            if (connectionsFrom(proto::clientAddress(link->peerIp(), link->forwardedAddress())) >= static_cast<size_t>(cfg_.maxConnectionsPerAddress))
            {
                if (link->path() == "/lobby")
                {
                    link->sendLine(kServerBusy);
                    link->closeGracefully();
                    retireWs(std::move(link), Clock::now());
                }
                else
                    link->close();
                continue;
            }
            if (link->path() == "/lobby")
            {
                const bool phone = proto::halfRateUserAgent(link->userAgent());
                const std::string address = proto::clientAddress(link->peerIp(), link->forwardedAddress()), country = link->country();
                countVisitor(address, country);
                addConn(std::move(link), phone, address, country);   // lines that arrived with the handshake wait in the link for acceptAndReadLobby
            }
            else if (link->path() == "/match")
            {
                auto p = std::make_unique<WsPeer>();
                p->link = std::move(link);
                wsPeers_.push_back(std::move(p));
            }
            else
                link->close();
        }
        const Clock::time_point now = Clock::now();
        for (size_t i = 0; i < wsPeers_.size();)
        {
            WsPeer &p = *wsPeers_[i];
            const PeerRef ref{nullptr, &p};
            const bool alive = p.link->pump();
            std::vector<uint8_t> packet;
            while (p.link->open() && !p.link->closing() && p.link->nextPacket(packet))
                if (!packet.empty())
                    onReceive(ref, std::vector<uint8_t>(packet.begin() + 1, packet.end()));   // the channel byte only matters to ENet
            if (!alive || !p.link->open() || p.link->closing())
            {
                int si = 0;
                if (Match *m = matchOf(ref, si))
                    log("lobby %s: %s's match connection closed: %s", lobbies_[static_cast<size_t>(m->lobby)].code.c_str(),
                        receiverOf(*m, si)->name.c_str(), p.link->closeWhy().c_str());
                onDisconnect(ref);
                if (p.link->closing() && p.link->open())
                    retireWs(std::move(p.link), now);
                wsPeers_.erase(wsPeers_.begin() + static_cast<long>(i));
                continue;
            }
            if (now - p.lastPing >= std::chrono::milliseconds(100))
            {
                p.link->ping();
                p.lastPing = now;
            }
            ++i;
        }
        for (size_t i = 0; i < wsClosing_.size();)
        {
            if (!wsClosing_[i].link->pump() || !wsClosing_[i].link->open() || now >= wsClosing_[i].deadline)
            {
                wsClosing_[i].link->close();
                wsClosing_.erase(wsClosing_.begin() + static_cast<long>(i));
                continue;
            }
            ++i;
        }
    }

    // player gone: neutral from the first frame of theirs the server doesn't have (everyone gets the earlier ones)
    void Server::dropSlot(Match &m, int si, bool recheck)
    {
        Slot &s = m.slots[static_cast<size_t>(si)];
        const bool world = lobbies_[static_cast<size_t>(m.lobby)].world;
        const std::string name = s.name;
        if (s.gone)
        {
            if (s.joiner)   // a joiner that reached the fight before it started, and went
            {
                s.peer = {};
                releaseSeat(m, s);
                if (world)
                    leaveWorldMember(m.lobby, name);
            }
            return;
        }
        s.gone = true;
        if (m.held.slot == si)
            clearHold(m);
        s.endedAt = Clock::now();
        const uint32_t frame = m.started ? m.inputs.nextMissing(si) : 0u;
        // in a world fight with drop-in a seat of 5 to 8 goes back to its bot: the server's bot inputs carry on from the first frame the server
        // lacks, so every member sees the same hand-back frame; a seat of 1 to 4 stays the player's and is neutral from there, except in a
        // parked fight, where it goes back to the bot mark too so that it parks (a seat of the game's players never becomes takeable:
        // takeableSeat starts after them)
        const bool handBack = world && m.dropIn && m.started && (static_cast<size_t>(si) >= kFirstTakeableSeat || m.parked);
        if (handBack)
        {
            writeSummary(m, lobbies_[static_cast<size_t>(m.lobby)], static_cast<size_t>(si), frame);   // the seat's next holder starts its own
            s.bot = true;
            if (m.parked)   // the seat parks: a thin spectator following it follows the first seat a player holds instead
            {
                const auto held = std::find_if(m.slots.begin(), m.slots.end(), [](const Slot &o) { return !o.gone && !o.bot; });
                const uint8_t to = held == m.slots.end() ? 0u : static_cast<uint8_t>(held - m.slots.begin());
                for (Slot &w : m.watchers)
                    if (w.thin && !w.gone && w.sceneSeat == si)
                        w.sceneSeat = to;
            }
            s.peer = {};
            releaseSeat(m, s);
        }
        else
        {
            if (m.started)
                m.inputs.drop(si, frame);
            for (std::vector<Slot> *list : {&m.slots, &m.watchers})   // the watchers run the seat neutral from there too
                for (Slot &o : *list)
                    if (o.peer && !o.gone)
                    {
                        send(o.peer, proto::kControl, proto::encode(proto::Drop{static_cast<uint8_t>(si), frame}), true);
                        o.dirty = true;
                    }
        }
        if (!m.started)
            m.hashes.clear();
        log("lobby %s: %s left the match (%s from frame %u)", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), name.c_str(),
            handBack ? "the bot's" : "neutral", frame);
        diagEvent(lobbies_[static_cast<size_t>(m.lobby)], "event=left player=" + name + " frame=" + std::to_string(frame) +
                                                           (handBack ? " seat=bot" : ""));
        if (world)
        {
            leaveWorldMember(m.lobby, name);
            sendWorld(m.lobby);
        }
        if (recheck)
            checkHashes(m);
    }

    // One line per player who played of a started match: into the lobby's file with their name, always (a player who dropped within seconds is the one to
    // look at), and into the day's summary file without it, only for a match of two or more players that lasted summaryMinSecs (the match's length, not each player's; the file has a size cap,
    // and a lobby opened and closed over and over could otherwise fill it; docs/ONLINE.md "Diagnostics", tools/diag_summary.py)
    void Server::writeSummaries(const Match &m, const Lobby &l)
    {
        if (!m.started)
            return;
        for (size_t i = 0; i < m.slots.size(); ++i)
            writeSummary(m, l, i);
    }

    void Server::writeSummary(const Match &m, const Lobby &l, size_t i, uint32_t endFrame)
    {
        const Slot &s = m.slots[i];
        const bool left = s.endedAt != Clock::time_point{};
        const Clock::time_point from = s.seatedAt != Clock::time_point{} ? s.seatedAt : m.startedAt;
        if (!s.joined || (s.joiner && s.bot) || (left && s.endedAt < from))
            return;
        const long secs = std::max<long>(0, std::chrono::duration_cast<std::chrono::seconds>((left ? s.endedAt : Clock::now()) - from).count());
        // the seat's kills and deaths over the frames this player held it, as the server's own copy of the fight counted them (never a
        // client's word): from its takeover (a joiner) to the frame it left, the frame the seat went neutral, or the match's end
        int kills = 0, deaths = 0;
        const uint32_t end = endFrame != kNoFrame ? endFrame : m.inputs.dropFrame(static_cast<int>(i));
        const bool scored = scoreOf(m, i, s.ownFrom, end, kills, deaths);
        const std::string body = "slot=" + std::to_string(i) + " country=" + (s.country.empty() ? "-" : s.country) + " via=" + (s.via.empty() ? "-" : s.via) + " transport=" +
                                 (s.viaWebSocket ? "ws" : "enet") + " hz=" + std::to_string(60 / m.step) + " players=" +
                                 std::to_string(m.slots.size()) + " secs=" + std::to_string(secs) + " " + s.stats.format() +
                                 (scored ? " kills=" + std::to_string(kills) + " deaths=" + std::to_string(deaths) : std::string());
        diagEvent(l, "event=summary player=" + s.name + " " + body);
        // the match's length so far, not this player's: one who left early still has a line in a match that lasted
        const long matchSecs = std::max<long>(0, std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - m.startedAt).count());
        if (m.slots.size() >= 2 && matchSecs >= cfg_.summaryMinSecs)   // the journal has the line above, and this one has no name
            archive_.append(archive_.summaryFile(), diag::utcNow() + " src=server lobby=" + l.code + " event=summary " + body);
    }

    bool Server::finishMatchIfEveryoneGone(int li)
    {
        Lobby &l = lobbies_[static_cast<size_t>(li)];
        if (!l.match)
            return false;
        for (const Slot &s : l.match->slots)
            if (!s.gone)
                return false;
        log("lobby %s: match over; lobby waiting again with %zu member(s)", l.code.c_str(), l.members.size());
        const bool waiters = bigMapWaiters(l) > 0;   // members that waited out a big fight: the next fight is theirs
        // its seats went before the start (ServerConfig::joinTimeoutMs): a joiner that waited in it fights the next one
        const bool neverStarted = !l.match->started;
        writeSummaries(*l.match, l);
        diagEvent(l, "event=match_over members=" + std::to_string(l.members.size()));
        clearHold(*l.match);
        dropWatchers(*l.match, "the fight is over");
        retireCopy(*l.match);
        l.match.reset();
        if (l.world)
        {
            if ((!l.worldQueuedJoiners.empty() || waiters || neverStarted) && !fighters(l).empty())
            {
                l.worldQueuedJoiners.clear();
                l.diagFile = archive_.begin(l.code, "lobby");
                l.worldCounting = true;
                l.worldStartAt = Clock::now() + std::chrono::milliseconds(cfg_.worldStartWaitMs);
                sendMembers(li);
                sendWorld(li);
                return true;
            }
            l.worldStarter = -1;
            l.worldRestarted = false;
            l.worldReturning.clear();
            l.worldSavedVotes.clear();
            l.worldQueuedJoiners.clear();
        }
        if (!closeIfEmpty(li))
            sendMembers(li);   // tells the members (each one's launcher) the lobby is waiting again
        return true;
    }

    void Server::tickMatches()
    {
        const Clock::time_point now = Clock::now();
        for (Lobby &l : lobbies_)
        {
            Match *m = l.match.get();
            if (!m)
                continue;
            if (!m->started && !m->refusal.empty())
            {
                // a refused seat: nobody plays this match; everyone already in hears who and why, and the lobby waits again
                log("lobby %s: match cancelled, %s", l.code.c_str(), m->refusal.c_str());
                for (Slot &s : m->slots)
                    if (s.peer && !s.gone)
                    {
                        dataOf(s.peer) = nullptr;
                        refuse(s.peer, "the match did not start: " + m->refusal);
                    }
                dropWatchers(*m, "the match did not start: " + m->refusal);
                const int li = m->lobby;
                std::vector<std::string> seated;
                for (const Slot &s : m->slots)
                    seated.push_back(s.name);
                retireCopy(*l.match);
                l.match.reset();
                if (l.world)   // its players were told; the world starts over rather than retrying with the same seats
                    for (const std::string &name : seated)
                        leaveWorldMember(li, name);
                if (!closeIfEmpty(li))
                    sendMembers(li);
                continue;
            }
            updateLoneWait(*m, l, now);
            if (!m->started)
            {
                bool all = true;
                for (Slot &s : m->slots)
                    all = all && (s.joined || s.gone);
                // a joiner's seat reserved in it (still the bot's) waits for the start with its member, who stays in the world
                if (!all && joinTimedOut(*m, l, now))
                    for (size_t i = 0; i < m->slots.size(); ++i)
                        if (!m->slots[i].joined && !(m->slots[i].gone && m->slots[i].joiner))
                            dropSlot(*m, static_cast<int>(i));
                if (all && !m->allJoinedSet)
                    m->allJoinedSet = true, m->allJoined = now;
                if (all && now - m->allJoined >= std::chrono::milliseconds(cfg_.startWaitMs))
                {
                    proto::Start st;
                    std::vector<uint32_t> rtt;
                    for (Slot &s : m->slots)
                    {
                        rtt.push_back(s.peer && !s.gone ? rttHighOf(s.peer) : 0u);
                        st.names.push_back(s.name);
                    }
                    st.delay = cfg_.forcedDelay ? cfg_.forcedDelay : proto::startDelay(rtt, proto::frameMs(m->step));
                    for (Slot &s : m->slots)
                    {
                        s.advised = s.path = st.delay;
                        if (s.joined && !s.gone)
                            s.stats.addDelay(st.delay);
                    }
                    m->lastPace = now;
                    m->delay = st.delay;
                    std::vector<bool> bots;
                    for (const Slot &s : m->slots)
                        bots.push_back(s.bot);
                    m->inputs = InputTimeline(static_cast<int>(m->slots.size()), st.delay, bots);
                    for (size_t i = 0; i < m->slots.size(); ++i)
                        if (m->slots[i].gone && !m->slots[i].bot)
                            m->inputs.drop(static_cast<int>(i), 0);
                    if (m->clock.on)   // nothing is sealed past the neutral start frames until the frames start moving
                    {
                        Match::ClockState &c = m->clock;
                        c.sealed = st.delay;
                        c.proposals.assign(m->slots.size(), {});
                        for (clock::Proposals &pr : c.proposals)
                            pr.startAt(st.delay);
                        c.slack.assign(m->slots.size(), {});
                        c.pace.assign(m->slots.size(), {});
                        c.rate.assign(m->slots.size(), {});
                        c.advice.assign(m->slots.size(), {});
                        c.behindSince.assign(m->slots.size(), Clock::time_point{});
                        c.firstRan = st.delay + std::min<uint32_t>(2u, st.delay);
                        c.ranSince.assign(m->slots.size(), Clock::time_point{});
                        c.last.assign(m->slots.size(), PadState{});
                    }
                    m->started = true;
                    m->startedAt = now;
                    m->loneWaitSince = {};   // the wait for the first fight frame starts (lonePageSilent)
                    std::string pings;
                    for (uint32_t r : rtt)
                        pings += (pings.empty() ? "" : ",") + std::to_string(r);
                    log("lobby %s: start, delay %u frame(s) (ping ms: %s)", l.code.c_str(), st.delay, pings.c_str());
                    diagEvent(l, "event=start delay=" + std::to_string(st.delay) + " rtt_level_ms=" + (pings.empty() ? "-" : pings));
                    m->lastDiag = m->lastBehind = now;
                    for (Slot &s : m->slots)
                        if (s.peer && !s.gone)
                        {
                            send(s.peer, proto::kControl, proto::encode(st), true);
                            for (size_t q = 0; q < m->slots.size(); ++q)
                                if (m->slots[q].gone && !m->slots[q].bot)
                                    send(s.peer, proto::kControl, proto::encode(proto::Drop{static_cast<uint8_t>(q), 0}), true);
                        }
                    if (m->clock.on && cfg_.clockOwnStart)   // each member at its own delay; the frames before the shared one stay neutral
                        for (size_t i = 0; i < m->slots.size(); ++i)
                        {
                            Slot &s = m->slots[i];
                            if (!s.peer || s.gone || s.bot)
                                continue;
                            // a WebSocket's round trip is measured from its first pong (ENet's always is); a forced delay wins
                            const bool known = s.peer.enet || s.peer.ws->link->pingMs() >= 0;
                            const uint32_t own = clock::ownStartDelay(known, rtt[i], st.delay, cfg_.forcedDelay != 0, proto::frameMs(m->step));
                            if (own == 0)
                                continue;
                            log("lobby %s: %s starts at its own delay %u, not the fight's %u (own round trip %u ms)", l.code.c_str(), s.name.c_str(), own,
                                st.delay, rtt[i]);
                            diagEvent(l, "event=delay player=" + s.name + " from=" + std::to_string(st.delay) + " to=" + std::to_string(own) +
                                             " rtt_level_ms=" + std::to_string(rtt[i]) + " own_start=1 clock=1");
                            s.advised = s.path = own;
                            s.stats.addDelay(own);
                            send(s.peer, proto::kControl, proto::encode(proto::Pace{own}), true);
                        }
                    for (Slot &s : m->slots)   // a joiner that reached the fight before it started
                        if (s.joiner && s.peer)
                            attachJoiner(*m, s);
                    for (Slot &w : m->watchers)   // a watcher that reached the fight before it started: in from the first frame
                        if (w.peer && !w.gone)
                            attachWatcher(*m, w);
                }
            }
            else if (!m->desynced)
            {
                pace(*m, l);
                diagTick(*m, l);
                if (m->clock.on)   // nobody waits for anybody: nobody holds the match back, and the seal writes the bots' inputs
                    tickClock(*m, l);
                else
                {
                    holdbackTick(*m, l);
                    fillBots(*m);
                }
                tickTransfer(*m);
                tickJoiners(*m);
                tickWatchers(*m);
                for (size_t i = 0; i < m->slots.size(); ++i)
                {
                    Slot &s = m->slots[i];
                    if (!s.peer || s.gone)
                        continue;
                    bool behind = ownAck(*m, i) != s.lastAckOwn;
                    for (size_t q = 0; q < m->slots.size(); ++q)
                        behind = behind || s.sendFrom(q) < relayEnd(*m, i, q);
                    if (s.dirty || (behind && now - s.lastSend > std::chrono::milliseconds(16)))
                        sendInputs(*m, static_cast<int>(i));
                }
                sendScenes(*m);
                for (size_t wi = 0; wi < m->watchers.size(); ++wi)
                {
                    Slot &w = m->watchers[wi];
                    if (!w.peer || w.gone || w.need[0] == kNoFrame)   // not attached yet: nothing to send
                        continue;
                    bool behind = false;
                    for (size_t q = 0; q < m->slots.size(); ++q)
                        behind = behind || w.sendFrom(q) < watcherRelayEnd(*m, w, q);
                    if (w.dirty || (behind && now - w.lastSend > std::chrono::milliseconds(16)))
                        sendInputs(*m, kWatcherTag + static_cast<int>(wi));
                }
                uint32_t oldest = 0xFFFFFFFFu;
                for (const Slot &s : m->slots)   // its acks of a seat that left stay at the drop frame and hold nothing back
                    if (!s.gone)
                        oldest = std::min(oldest, watcherNeed(*m, s));
                for (const Slot &w : m->watchers)   // a watcher must get every input it has not acked (bounded by tickWatchers' lag rule)
                    if (!w.gone)
                        oldest = std::min(oldest, watcherNeed(*m, w));
                if (m->transfer.active)   // a joiner that reaches the fight while the state is on its way gets the inputs from the frame asked
                    oldest = std::min(oldest, m->transfer.asked);
                if (m->transfer.cached)   // the next watcher gets the kept state and runs the inputs from its frame
                    oldest = std::min(oldest, m->transfer.frame);
                if (oldest != 0xFFFFFFFFu)
                    m->inputs.discardBefore(oldest);
            }
            finishMatchIfEveryoneGone(m->lobby);
        }
    }

    void Server::fillBots(Match &m)
    {
        uint32_t newest = 0;
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (!m.slots[i].gone)
                newest = std::max(newest, m.inputs.nextMissing(static_cast<int>(i)));
        bool filled = false;
        for (size_t k = 0; k < m.slots.size(); ++k)
        {
            if (!m.slots[k].bot)
                continue;
            for (uint32_t f = m.inputs.nextMissing(static_cast<int>(k)); f < newest; ++f)
                m.inputs.set(static_cast<int>(k), f, PadState::botInput()), filled = true;
        }
        if (filled)
            for (Slot &s : m.slots)
                s.dirty = true;
    }

    // ---- the server clock (docs/investigacoes/2026-12-06/server-clock) ----

    namespace
    {
        std::chrono::steady_clock::duration framePeriod(int step)
        {
            return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double, std::milli>(proto::frameMs(step)));
        }
    }

    Server::Clock::time_point Server::clockDeadline(const Match &m, uint32_t frame) const
    {
        const Match::ClockState &c = m.clock;
        if (c.stepFrom == kNoFrame)
            return c.t0 + framePeriod(m.step) * (static_cast<int64_t>(frame) + 1);
        if (frame < c.stepFrom)   // (#124) the frames before the switch keep their period, the ones from it take the new one
            return c.t0 + framePeriod(c.stepBefore) * (static_cast<int64_t>(frame) + 1);
        return c.t0 + framePeriod(c.stepBefore) * static_cast<int64_t>(c.stepFrom) +
               framePeriod(c.stepTo) * (static_cast<int64_t>(frame - c.stepFrom) + 1);
    }

    uint32_t Server::ownAck(const Match &m, size_t slot)
    {
        return m.clock.on ? m.clock.proposals[slot].next() : m.inputs.nextMissing(static_cast<int>(slot));
    }

    void Server::onProposals(Match &m, int si, const proto::InputRun &own)
    {
        const size_t i = static_cast<size_t>(si);
        if (m.slots[i].bot)   // a joiner's seat is the bot's until its takeover
            return;
        std::vector<PadState> states = own.states;
        for (PadState &st : states)
            st.cam = static_cast<uint16_t>(st.cam & ~PadState::kBotMark);   // only the server marks a seat as the AI's
        clock::Proposals &pr = m.clock.proposals[i];
        const uint32_t before = pr.next();
        const uint32_t lead = static_cast<uint32_t>(kClockLeadMs / proto::frameMs(m.step));
        pr.add(own.first, states, m.clock.sealed + lead);
        if (!m.clock.moving || !(m.paceWarmedUp || m.slots[i].warmedUp))   // the fight's first second (stage load, first frames) says nothing of the path
            return;
        const Clock::time_point now = Clock::now();
        const Slot &s = m.slots[i];
        clock::Pace &pace = m.clock.pace[i];
        const int lag = static_cast<int>(m.clock.sealed) - static_cast<int>(reach(m, i));
        pace.add(now, lag);
        if (pr.next() > before && canSwitchStep(m))   // only new proposals: a stopped game's client still sends acks and resends
        {
            clock::RateWatch &rate = m.clock.rate[i];
            rate.add(now, lag);
            if (rate.fallingBehind())
                switchToHalfRate(m, i);
        }
        if (!pace.keeping(now, s.advised, s.budget))   // proposals of a game behind or slipping behind say nothing of its path
            return;
        for (uint32_t f = before; f < pr.next(); ++f)
            m.clock.slack[i].add(now, std::chrono::duration<double, std::milli>(clockDeadline(m, f) - now).count());
    }

    bool Server::canSwitchStep(const Match &m) const
    {
        const Match::ClockState &c = m.clock;
        // not a world: it takes drop-ins, and a joiner loads a state that may be from before the switch while Step carries only the new
        // step; whoever lets drop-ins into a switched match must first send the step the fight started with
        if (!cfg_.stepSwitch || lobbies_[static_cast<size_t>(m.lobby)].world || !c.on || !c.moving || m.step != 1 || c.stepFrom != kNoFrame)
            return false;
        auto knows = [](const Slot &s) { return s.gone || s.bot || s.helloWire >= proto::kWireStepSwitch; };
        return std::all_of(m.slots.begin(), m.slots.end(), knows) && std::all_of(m.watchers.begin(), m.watchers.end(), knows);
    }

    void Server::switchToHalfRate(Match &m, size_t si)
    {
        Match::ClockState &c = m.clock;
        uint32_t ahead = 0;
        for (const Slot &s : m.slots)
            if (!s.gone)
                ahead = std::max(ahead, s.advised + proto::kMaxClockWindow);   // (any window it may run with: stepHold)
        c.stepBefore = m.step, c.stepTo = 2;
        c.stepFrom = c.sealed + ahead + static_cast<uint32_t>(kStepLeadMs / proto::frameMs(m.step));
        const std::vector<uint8_t> step = proto::encode(proto::Step{c.stepFrom, static_cast<uint8_t>(c.stepTo)});
        for (std::vector<Slot> *list : {&m.slots, &m.watchers})
            for (Slot &s : *list)
                if (!s.gone && s.peer)
                    send(s.peer, proto::kControl, step, true);
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        log("lobby %s: %s's game cannot hold %d frames a second: the match runs at %d Hz from frame %u", l.code.c_str(), m.slots[si].name.c_str(),
            60 / c.stepBefore, 60 / c.stepTo, c.stepFrom);
        diagEvent(l, "event=step_switch player=" + m.slots[si].name + " frame=" + std::to_string(c.stepFrom) + " hz=" + std::to_string(60 / c.stepTo));
    }

    void Server::sealFrame(Match &m)
    {
        const uint32_t f = m.clock.sealed;
        if (f == m.clock.stepFrom)
        {
            m.step = m.clock.stepTo;
            const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
            log("lobby %s: the server clock runs at %d Hz from frame %u", l.code.c_str(), 60 / m.step, f);
        }
        for (size_t q = 0; q < m.slots.size(); ++q)
        {
            const int qi = static_cast<int>(q);
            if (m.inputs.has(qi, f))   // a seat that left: neutral from its drop frame
                continue;
            const Slot &s = m.slots[q];
            PadState in;
            if (s.bot || f < s.ownFrom)   // a bot's seat, or a joiner's before its takeover
                in = PadState::botInput();
            else
            {
                // with nothing for the frame its previous input repeats; a seat that was the bot's repeats nothing of the AI's
                const PadState previous = m.clock.last[q].bot() ? PadState{} : m.clock.last[q];
                in = m.clock.proposals[q].seal(f, previous);
            }
            m.clock.last[q] = in;
            m.inputs.set(qi, f, in);
        }
        ++m.clock.sealed;
        for (Slot &o : m.slots)
            o.dirty = true;
        for (Slot &w : m.watchers)
            w.dirty = true;
    }

    int Server::humanSeats(const Match &m) const
    {
        return static_cast<int>(std::count_if(m.slots.begin(), m.slots.end(), [](const Slot &s) { return s.peer && !s.gone; }));
    }

    int Server::loneSeat(const Match &m, const Lobby &l) const
    {
        if (!l.world || humanSeats(m) != 1 || watcherCount(l) > 0 || bigMapWaiters(l) > 0)
            return -1;
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (m.slots[i].peer && !m.slots[i].gone)
                return m.slots[i].thin ? -1 : static_cast<int>(i);
        return -1;
    }

    int Server::unconnectedLoneSeat(const Match &m) const
    {
        int waiting = -1, humans = 0;
        for (size_t i = 0; i < m.slots.size(); ++i)
            if (!m.slots[i].bot && !m.slots[i].gone)
            {
                ++humans;
                if (!m.slots[i].joined)
                    waiting = static_cast<int>(i);
            }
        return humans == 1 ? waiting : -1;
    }

    size_t Server::humansBesides(const Lobby &l, const std::string &name) const
    {
        const std::vector<int> seated = fighters(l);
        return static_cast<size_t>(std::count_if(seated.begin(), seated.end(), [&](int ci) { return conns_[static_cast<size_t>(ci)]->name != name; })) +
               static_cast<size_t>(watcherCount(l));
    }

    bool Server::joinTimedOut(Match &m, const Lobby &l, Clock::time_point now)
    {
        const bool late = now - m.created > std::chrono::milliseconds(cfg_.joinTimeoutMs);
        if (!l.world)
            return late;
        // the world's only human, its game not connected yet: a page still downloading it
        const int waiting = unconnectedLoneSeat(m);
        if (waiting < 0)
        {
            m.secondHumanAt = {};
            return late;
        }
        if (humansBesides(l, m.slots[static_cast<size_t>(waiting)].name) > 0)   // a second human: it waits for nobody's download
        {
            const Conn *c = lobbyConn(m, l, waiting);
            // no lone wait applies to an open link without pings: joinTimeoutMs; a closed one (its page gone) gets the countdown
            if (c && !dynamic_cast<const WsLink *>(c->link.get()))
            {
                m.secondHumanAt = {};
                return late;
            }
            if (m.secondHumanAt == Clock::time_point{})
                m.secondHumanAt = now;
            return now - m.created > std::chrono::milliseconds(cfg_.loneLoadMs) ||
                   now - m.secondHumanAt > std::chrono::milliseconds(cfg_.clockStartTimeoutMs);
        }
        m.secondHumanAt = {};
        // waited for while its page lives (updateLoneWait); a link without pings (a native game's TCP line) keeps joinTimeoutMs
        return m.loneWait == Match::LoneWait::over || (m.loneWait == Match::LoneWait::none && late);
    }

    void Server::updateLoneWait(Match &m, const Lobby &l, Clock::time_point now)
    {
        int seat = -1;
        if (l.world && !m.started)   // its game not connected, nobody else in the world
        {
            seat = unconnectedLoneSeat(m);
            if (seat >= 0 && humansBesides(l, m.slots[static_cast<size_t>(seat)].name) > 0)
                seat = -1;
        }
        else if (l.world && m.clock.on)   // its first fight frame not run, whether the frames moved meanwhile (a second human came and went) or not
        {
            seat = loneSeat(m, l);
            if (seat >= 0 && (static_cast<size_t>(seat) >= m.clock.ranSince.size() || m.clock.ranSince[static_cast<size_t>(seat)] != Clock::time_point{}))
                seat = -1;
        }
        if (seat < 0)
        {
            m.loneWaitSince = {};
            m.loneWait = Match::LoneWait::none;
            return;
        }
        if (m.loneWaitSince == Clock::time_point{})   // this wait begins: loneLoadMs and the page's silence count from now
            m.loneWaitSince = now;
        const std::optional<bool> silent = lonePageSilent(m, l, seat, now);
        if (!silent && !m.started)   // a link without pings says nothing of a page still downloading: no wait
        {
            m.loneWait = Match::LoneWait::none;
            return;
        }
        m.loneWait = silent.value_or(false) || now - m.loneWaitSince >= std::chrono::milliseconds(cfg_.loneLoadMs) ? Match::LoneWait::over
                                                                                                         : Match::LoneWait::waited;
    }

    const Server::Conn *Server::lobbyConn(const Match &m, const Lobby &l, int seat) const
    {
        const Conn *c = nullptr;
        for (int mi : l.members)
            if (conns_[static_cast<size_t>(mi)]->name == m.slots[static_cast<size_t>(seat)].name && !conns_[static_cast<size_t>(mi)]->watcher)
                c = conns_[static_cast<size_t>(mi)].get();
        return c;
    }

    std::optional<bool> Server::lonePageSilent(Match &m, const Lobby &l, int seat, Clock::time_point now)
    {
        const Conn *c = lobbyConn(m, l, seat);
        const WsLink *ws = c ? dynamic_cast<const WsLink *>(c->link.get()) : nullptr;
        if (!ws)   // a link without pings (a native game's TCP line) says nothing of its life
            return std::nullopt;
        if (now - m.lonePingAt >= std::chrono::seconds(1))   // the lobby's own pings stop while its world has a match
        {
            c->link->ping();
            m.lonePingAt = now;
        }
        // the browser answers pings by itself, busy or not: silence is a page that died without closing its link. The lobby pings
        // nobody during a fight, so a pong older than this wait (from before a city change, or before a second human came and went)
        // is no silence of the page's: the silence counts from the wait's beginning at the latest
        Clock::time_point heard = m.loneWaitSince;
        if (ws->pongs() > 0)
            heard = std::max(heard, Clock::time_point(std::chrono::microseconds(ws->lastPongSentUs())));
        return now - heard > std::chrono::milliseconds(cfg_.lobbySilenceMs);
    }

    void Server::tickClock(Match &m, Lobby &l)
    {
        const Clock::time_point now = Clock::now();
        Match::ClockState &c = m.clock;
        // A world fight's one human holds up nobody: the clock waits for it (ServerConfig::loneLoadMs). A second human (a joiner's seat,
        // a watcher, a member waiting out a big-map fight for the next one) ends that: the formerly lone member gets its grace from
        // then, and with no copy to stream it if it cannot keep up, the copy is asked for now and a take-out waits copyChanceMs for it.
        // Back to one human (the joiner left): waited for again
        const int lone = loneSeat(m, l);
        if (lone != c.lone)
        {
            if (c.lone >= 0 && humanSeats(m) + watcherCount(l) + bigMapWaiters(l) > 1)
            {
                const size_t was = static_cast<size_t>(c.lone);
                if (c.ranSince[was] != Clock::time_point{})
                    c.ranSince[was] = now, c.behindSince[was] = {};
                c.loneEndedAt = now;
                if (!refereeOf(m))
                {
                    worldPlayedAt_ = now;   // the copy VM is wanted from now (copyWanted)
                    c.copyChanceUntil = now + std::chrono::milliseconds(cfg_.copyChanceMs);
                }
                log("lobby %s: %s is no longer the fight's only human: the clock keeps the fight's pace%s", l.code.c_str(),
                    m.slots[was].name.c_str(), refereeOf(m) ? "" : " (the copy is asked for)");
            }
            if (lone >= 0)
            {
                c.loneNext = c.proposals[static_cast<size_t>(lone)].next();
                c.loneMovedAt = now;
                c.behindSince[static_cast<size_t>(lone)] = {};
                log("lobby %s: %s is the fight's only human: the clock waits for its game", l.code.c_str(), m.slots[static_cast<size_t>(lone)].name.c_str());
            }
            c.lone = lone;
        }
        // A member's game ran its first fight frame once it proposed the frames sampled at the end of its first two (one with a delay
        // of 1). The first goes out before the page has drawn that frame, and a page drawing in software can take seconds on its first
        // draw: a clock started on the first proposal alone, or a grace counted from it, takes that member out before it has drawn
        bool all = true;
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            const Slot &s = m.slots[i];
            if (!s.peer || s.gone || s.bot || c.ranSince[i] != Clock::time_point{})
                continue;
            if (c.proposals[i].next() >= c.firstRan)
                c.ranSince[i] = now;
            else
                all = false;
        }
        // a lone member loading the stage is waited for while its page lives, up to loneLoadMs (updateLoneWait); only once that wait is
        // over (not while it is undecided) is it taken out below
        const bool loneOver = lone >= 0 && m.loneWait == Match::LoneWait::over;
        if (!c.moving)
        {
            // every member's game there, or clockStartWaitMs: one slow device holds nobody back, it catches up on the sealed frames
            // (a lone member: as long as it is waited for, the time a phone on a slow line takes to load a whole city)
            if (!all && (lone >= 0 ? !loneOver : now - m.startedAt < std::chrono::milliseconds(cfg_.clockStartWaitMs)))
                return;
            c.moving = true;
            c.movingSince = now;
            c.t0 = now - framePeriod(m.step) * static_cast<int64_t>(c.sealed);   // the first frame to seal is due now
            const long waited = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - m.startedAt).count());
            log("lobby %s: the server clock starts at frame %u (%ld ms after the start%s)", l.code.c_str(), c.sealed, waited,
                all ? "" : ", not every member's game was there yet");
            diagEvent(l, "event=clock_start frame=" + std::to_string(c.sealed) + " ms=" + std::to_string(waited) + " all=" + (all ? "1" : "0"));
        }
        if (cfg_.testStepAt > 0u && c.sealed >= cfg_.testStepAt && canSwitchStep(m))
            switchToHalfRate(m, 0);
        for (int n = 0; n < kClockSealsPerTick && now >= clockDeadline(m, c.sealed); ++n)
        {
            // alone, no frame is sealed before the member's proposal for it, its first fight frame included (the frames may have moved
            // for a second human who came and went while it loaded): it never falls behind, and once the proposal comes the frames go
            // on from then at the fight's pace (the deadlines move by the wait: no burst, now or when a second human comes)
            if (lone >= 0 && c.proposals[static_cast<size_t>(lone)].next() <= c.sealed)
            {
                c.t0 += now - clockDeadline(m, c.sealed);
                break;
            }
            sealFrame(m);
        }
        // A member whose inputs trail the sealed frames by more than clockBehindMs, and still do clockBehindMs later: its game fell behind
        // the clock (stopped, in the background, too slow) or it does not acknowledge what it gets. A member that catches up within that
        // time stays: after the server's own stall every member is behind until the burst of frames reaches it. Not in the first
        // clockGraceMs after both the frames moving and the member's own first frame; a member whose game never ran its first frame is
        // taken out clockStartTimeoutMs after the start
        // (#124: across a switch of the step each frame counts by its own period, so the member the switch keeps in is not out at it)
        const uint32_t limit = proto::framesSpanning(cfg_.clockBehindMs, c.sealed, m.step, c.stepFrom, c.stepBefore, c.stepTo);
        // a private match (ServerConfig::privateClock) gives a member behind clockLoadMs: a stage reloaded mid-match stops a slow device's
        // game that long, and nobody else waits for it
        const int behindFor = l.world ? cfg_.clockBehindMs : std::max(cfg_.clockBehindMs, cfg_.clockLoadMs);
        for (size_t i = 0; i < m.slots.size(); ++i)
        {
            Slot &s = m.slots[i];
            if (!s.peer || s.gone || s.bot)
                continue;
            // bounded by s.loadBy (repairLoadMs): neither demoted nor kicked by behind_clock mid-repair. A donor whose share of the
            // fight's state is still on its way is not behind either: on a slow uplink its proposals wait behind the state's bytes.
            // Bounded by snapshotTimeoutMs: a donor that misses it is asked no more (tickTransfer) and counts again from then
            if (s.repairing || sendingState(m, static_cast<int>(i)))
            {
                c.behindSince[i] = {};
                continue;
            }
            if (c.ranSince[i] == Clock::time_point{})
            {
                // alone: as long as it is waited for (updateLoneWait); one still loading when the lone state ended gets
                // clockStartTimeoutMs from then
                const bool alone = static_cast<int>(i) == lone;
                const Clock::time_point from = std::max(m.startedAt, c.loneEndedAt);
                if (alone ? !loneOver : now - from < std::chrono::milliseconds(cfg_.clockStartTimeoutMs))
                    continue;
                send(s.peer, proto::kControl,
                     proto::encode(proto::Reject{"you were taken out of the match: your game did not start the fight in time (the others play on)"}), true);
                if (alone && now - m.loneWaitSince < std::chrono::milliseconds(cfg_.loneLoadMs))
                    log("lobby %s: %s's page answered no ping for %d ms before its game ran its first fight frame: taken out", l.code.c_str(),
                        s.name.c_str(), cfg_.lobbySilenceMs);
                else
                    log("lobby %s: %s's game did not run its first fight frame within %d ms: taken out", l.code.c_str(), s.name.c_str(),
                        alone ? cfg_.loneLoadMs : cfg_.clockStartTimeoutMs);
                diagEvent(l, "event=dropped player=" + s.name + " reason=no_first_frame");
                dropSlot(m, static_cast<int>(i));
                continue;
            }
            if (static_cast<int>(i) == lone)
            {
                // waited for, never behind: only a game that stopped for good (nothing proposed for loneGoneMs) is taken out
                c.behindSince[i] = {};
                if (const uint32_t next = c.proposals[i].next(); next != c.loneNext)
                    c.loneNext = next, c.loneMovedAt = now;
                if (now - c.loneMovedAt < std::chrono::milliseconds(cfg_.loneGoneMs))
                    continue;
                char why[160];
                std::snprintf(why, sizeof why, "you were taken out of the match: your game stopped (nothing came from it for %d s)",
                              cfg_.loneGoneMs / 1000);
                send(s.peer, proto::kControl, proto::encode(proto::Reject{why}), true);
                log("lobby %s: %s's game sent nothing for %d ms, alone in the fight: taken out", l.code.c_str(), s.name.c_str(), cfg_.loneGoneMs);
                diagEvent(l, "event=dropped player=" + s.name + " reason=lone_gone");
                dropSlot(m, static_cast<int>(i));
                continue;
            }
            if (now - std::max(c.movingSince, c.ranSince[i]) < std::chrono::milliseconds(cfg_.clockGraceMs))
                continue;
            const uint32_t next = std::min(c.proposals[i].next(), watcherNeed(m, s));
            if (c.sealed <= next + limit)
            {
                c.behindSince[i] = {};
                continue;
            }
            if (c.behindSince[i] == Clock::time_point{})
                c.behindSince[i] = now;
            if (now - c.behindSince[i] < std::chrono::milliseconds(behindFor))
                continue;
            const double behindS = proto::spanMs(next, c.sealed, m.step, c.stepFrom, c.stepBefore, c.stepTo) / 1000.0;
            if (demote(m, i, behindS))
            {
                c.behindSince[i] = {};
                continue;
            }
            if (now < c.copyChanceUntil && !refereeOf(m))
                continue;   // the copy asked for when the lone state ended may still come and stream it (a wake takes 17 to 19 s)
            char why[200];
            std::snprintf(why, sizeof why, "you were taken out of the match: your device or connection could not keep up (your game was %.1f s "
                          "behind the fight; the others play on)", behindS);
            send(s.peer, proto::kControl, proto::encode(proto::Reject{why}), true);
            log("lobby %s: %s is %.1f s behind the server clock: taken out", l.code.c_str(), s.name.c_str(), behindS);
            char ev[96];
            std::snprintf(ev, sizeof ev, " reason=behind_clock behind_s=%.1f", behindS);
            diagEvent(l, "event=dropped player=" + s.name + ev);
            dropSlot(m, static_cast<int>(i));
        }
    }

    // `si`: a seat, or kWatcherTag + a watcher's index (a watcher gets every seat's inputs up to watcherRelayEnd and no ack of its own)
    void Server::sendInputs(Match &m, int si)
    {
        const bool watcher = si >= kWatcherTag;
        Slot &s = *receiverOf(m, si);
        proto::Inputs out;
        out.ackOwn = watcher ? 0u : ownAck(m, static_cast<size_t>(si));
        for (size_t q = 0; q < m.slots.size(); ++q)
        {
            const uint32_t end = watcher ? watcherRelayEnd(m, s, q) : relayEnd(m, static_cast<size_t>(si), q);
            const uint32_t from = s.sendFrom(q), to = std::min(end, from + static_cast<uint32_t>(proto::kMaxRun));
            if (from >= to)
                continue;
            s.sent[q] = to;
            proto::InputRun r;
            r.player = static_cast<uint8_t>(q);
            r.first = from;
            for (uint32_t f = from; f < to; ++f)
                r.states.push_back(m.inputs.get(static_cast<int>(q), f));
            out.runs.push_back(std::move(r));
        }
        send(s.peer, proto::kInputs, proto::encode(out), false);
        ++s.window.outPackets;
        s.lastAckOwn = out.ackOwn;
        s.lastSend = Clock::now();
        s.dirty = false;
    }

    void Server::checkHashes(Match &m)
    {
        // the 128 KB blocks of the lower 32 MB whose hashes differ between two members' reports (added to `blocks` once each, sorted)
        auto differingBlocks = [](const Match::SlotHash &a, const Match::SlotHash &b, std::vector<size_t> &blocks) {
            for (size_t k = 0; k < a.blocks.size() && k < b.blocks.size() && k < proto::kHashBlocks; ++k)
                if (a.blocks[k] != b.blocks[k] && std::find(blocks.begin(), blocks.end(), k) == blocks.end())
                    blocks.push_back(k);
            std::sort(blocks.begin(), blocks.end());
        };
        // those blocks with their guest addresses (python tools/statediff.py --blocks <list> names the symbols): the first few for the
        // players, all of them for the server log
        auto blockList = [](const std::vector<size_t> &blocks, std::string &shown, std::string &all) {
            for (size_t k = 0; k < blocks.size(); ++k)
            {
                char b[48];
                std::snprintf(b, sizeof b, "%zu (0x%07zx)", blocks[k], blocks[k] * (32u * 1024u * 1024u / proto::kHashBlocks));
                all += (k ? ", " : "") + std::string(b);
                if (k < 4)
                    shown += (k ? ", " : "") + std::string(b);
                else if (k == 4)
                    shown += " +" + std::to_string(blocks.size() - 4) + " more";
            }
        };
        struct TakeOut { int slot; uint32_t frame; std::string blocks; };
        std::vector<TakeOut> out;   // members outside the majority on a frame (quorum), taken out once the loop is done
        for (auto it = m.hashes.begin(); it != m.hashes.end();)
        {
            const uint32_t frame = it->first;
            auto &v = it->second;
            v.resize(m.slots.size());
            bool complete = true;
            std::vector<quorum::Vote> votes;   // the members still in the match on this frame
            for (size_t i = 0; i < v.size(); ++i)
            {
                if (m.slots[i].gone || frame < m.slots[i].hashFrom || m.inputs.dropped(static_cast<int>(i), frame))
                    continue;
                if (!v[i])
                {
                    complete = false;
                    break;
                }
                votes.push_back({static_cast<int>(i), v[i]->hash});
            }
            if (!complete)
            {
                ++it;
                continue;
            }
            // the server's own copy referees: its hash for the frame decides, so the frame waits for it while the copy is in the fight, at
            // most copyBehindMs (then the copy is out and this frame is judged again without it)
            std::optional<uint64_t> referee;
            const auto rh = m.refereeHashes.find(frame);
            if (refereeOf(m) && !m.refereeLate)
            {
                if (rh == m.refereeHashes.end())
                {
                    const Clock::time_point now = Clock::now();
                    m.refereeWaits.emplace(frame, now);
                    if (now - m.refereeWaits.begin()->second <= std::chrono::milliseconds(cfg_.copyBehindMs))
                    {
                        ++it;
                        continue;
                    }
                    if (!cfg_.copyStallKeepsSeats)
                    {
                        dropReferee(m, "behind (no hash of frame " + std::to_string(frame) + " within " + std::to_string(cfg_.copyBehindMs) +
                                           " ms of the players')");
                        continue;
                    }
                    refereeLate(m, frame);   // this frame and the ones after are judged without it until it catches up
                }
                else
                    referee = rh->second.hash;
            }
            const quorum::Verdict q = quorum::judge(votes, referee);
            std::vector<size_t> copyBlocks;   // q.refereeOut: where the copy's state differs from the members' majority
            if (q.refereeOut)
            {
                const auto held = std::find_if(votes.begin(), votes.end(), [&](const quorum::Vote &o) { return q.hasMajority && o.hash == q.majority; });
                if (held != votes.end())
                    differingBlocks(*v[static_cast<size_t>(held->slot)], rh->second, copyBlocks);
            }
            if (referee && !q.refereeOut)
                ++m.refereed;
            if (referee)
            {
                const auto waited = m.refereeWaits.find(frame);
                const double ms = waited == m.refereeWaits.end() ? 0.0 : std::chrono::duration<double, std::milli>(Clock::now() - waited->second).count();
                m.copyWait.sumMs += ms, m.copyWait.maxMs = std::max(m.copyWait.maxMs, ms), ++m.copyWait.frames;
            }
            if (rh != m.refereeHashes.end())
                m.refereeHashes.erase(m.refereeHashes.begin(), std::next(rh));
            m.refereeWaits.erase(m.refereeWaits.begin(), m.refereeWaits.upper_bound(frame));
            if (q.refereeOut)   // no member holds the copy's state: the copy is the one out, the members' quorum goes on
            {
                std::string shown, all;
                blockList(copyBlocks, shown, all);
                const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
                log("lobby %s: the server's copy of the fight differs from every member on frame %u%s%s", l.code.c_str(), frame,
                    copyBlocks.empty() ? "" : "; blocks ", all.c_str());
                diagEvent(l, "event=sim_desync frame=" + std::to_string(frame) + " blocks=" + std::to_string(copyBlocks.size()) +
                                 (copyBlocks.empty() ? "" : " first_block=" + std::to_string(copyBlocks.front())));
                dropReferee(m, "the server's copy of the fight differs from every player on frame " + std::to_string(frame), frame);
            }
            if (q.hasMajority)   // what the joiners' states are checked against
            {
                m.agreed[frame] = q.majority;
                if (m.agreed.size() > 512u)
                    m.agreed.erase(m.agreed.begin());
                if (m.refereeLate)   // judged without the copy: who held it, for when the copy comes back
                {
                    std::vector<int> &held = m.lateHolders[frame];
                    for (const quorum::Vote &o : votes)
                        if (o.hash == q.majority)
                            held.push_back(o.slot);
                    if (m.lateHolders.size() > 512u)
                        m.lateHolders.erase(m.lateHolders.begin());
                }
            }
            // the RAM above 32 MB (the block hashes after the first 256, from builds that send them): report-only, among the members
            // whose total agrees with the majority's; the first few differences of a match are logged
            if (!q.endAll && !m.desynced && m.stateReports < kStateReports)
            {
                const Match::SlotHash *ref = nullptr;
                std::vector<std::string> differ;
                std::vector<size_t> blocks;
                for (const quorum::Vote &o : votes)
                {
                    const Match::SlotHash &h = *v[static_cast<size_t>(o.slot)];
                    if (h.blocks.size() <= proto::kHashBlocks || std::find(q.out.begin(), q.out.end(), o.slot) != q.out.end())
                        continue;
                    if (!ref)
                    {
                        ref = &h;
                        continue;
                    }
                    bool d = false;
                    for (size_t k = proto::kHashBlocks; k < h.blocks.size() && k < ref->blocks.size(); ++k)
                        if (h.blocks[k] != ref->blocks[k])
                        {
                            d = true;
                            if (std::find(blocks.begin(), blocks.end(), k) == blocks.end())
                                blocks.push_back(k);
                        }
                    if (d)
                        differ.push_back(m.slots[static_cast<size_t>(o.slot)].name);
                }
                if (!differ.empty())
                {
                    ++m.stateReports;
                    std::sort(blocks.begin(), blocks.end());
                    std::string shown, all;
                    blockList(blocks, shown, all);
                    log("lobby %s: memory above 32 MB differs on frame %u (report only): %s; blocks %s", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(),
                        frame, join(differ, ",").c_str(), all.c_str());
                    diagEvent(lobbies_[static_cast<size_t>(m.lobby)], "event=state_report frame=" + std::to_string(frame) + " differ=" +
                                                                       join(differ, ",") + " blocks=" + std::to_string(blocks.size()));
                }
            }
            if (q.endAll && !m.desynced)
            {
                const int first = votes.front().slot;
                std::vector<std::string> differ;
                std::vector<size_t> blocks;   // 128 KB blocks whose hash differs from the first player's, in any differing player
                for (const quorum::Vote &o : votes)
                    if (o.hash != votes.front().hash)
                    {
                        differ.push_back(m.slots[static_cast<size_t>(o.slot)].name);
                        differingBlocks(*v[static_cast<size_t>(first)], *v[static_cast<size_t>(o.slot)], blocks);
                    }
                m.desynced = true;
                clearHold(m);
                std::string detail = "state differs on frame " + std::to_string(frame) + ": " + m.slots[static_cast<size_t>(first)].name + " vs " +
                                     join(differ, ",");
                std::string shown, all;
                blockList(blocks, shown, all);
                log("lobby %s: DESYNC %s%s%s", lobbies_[static_cast<size_t>(m.lobby)].code.c_str(), detail.c_str(), blocks.empty() ? "" : "; blocks ",
                    all.c_str());
                diagEvent(lobbies_[static_cast<size_t>(m.lobby)], "event=desync frame=" + std::to_string(frame) + " differ=" + join(differ, ",") +
                                                                   " blocks=" + std::to_string(blocks.size()));
                if (!blocks.empty())
                    detail += "; blocks " + shown;
                for (Slot &s : m.slots)
                    if (s.peer && !s.gone)
                        send(s.peer, proto::kControl, proto::encode(proto::Desync{frame, detail}), true);
            }
            else if (!q.out.empty() && !m.desynced)
            {
                // taken out after the loop: dropSlot checks the hashes again
                for (const int o : q.out)
                {
                    std::vector<size_t> blocks;
                    differingBlocks(*v[static_cast<size_t>(q.reference)], *v[static_cast<size_t>(o)], blocks);
                    std::string shown, all;
                    blockList(blocks, shown, all);
                    out.push_back({o, frame, all});
                }
                m.hashes.erase(it);
                break;
            }
            it = m.hashes.erase(it);
        }
        // every member outside the majority leaves before the later frames are judged, so none of them votes on those frames
        for (const TakeOut &t : out)
            takeOutOnDesync(m, t.slot, t.frame, t.blocks);
        if (!out.empty())
            checkHashes(m);
        for (size_t i = 0; i < m.slots.size(); ++i)   // the joiners' hashes against the states the room agreed on
            if (m.slots[i].joiner && !m.slots[i].joinerHashes.empty())
                checkJoiner(m, static_cast<int>(i));
        for (size_t wi = 0; wi < m.watchers.size(); ++wi)   // and the watchers', report-only for the room
            if (!m.watchers[wi].gone && !m.watchers[wi].joinerHashes.empty())
                checkWatcher(m, wi);
    }

    bool Server::repair(Match &m, int si, uint32_t frame, const std::string &blocks)
    {
        Slot &s = m.slots[static_cast<size_t>(si)];
        const Clock::time_point now = Clock::now();
        if (!s.repairable || s.repairing || !s.peer || s.thin || s.bot || !refereeOf(m) ||
            (s.repairedAt != Clock::time_point{} && now - s.repairedAt < std::chrono::milliseconds(kRepairMs)))
            return false;
        // a joiner again: it waits for the copy's state (stateWaiters), and once its game says it loaded it (onRepaired) its hashes go to
        // the joiner's check until kJoinerChecks of them match the room's; its seat stays its own (its proposals go on), so nobody waits
        // for it
        s.joiner = true;
        s.hasState = false;
        s.stateSent = 0;
        s.hashFrom = s.checkFrom = kNoFrame;
        s.hashesMatched = 0;
        s.checked = false;
        s.matchedThrough = 0;
        s.joinerHashes.clear();
        s.repairing = true;
        s.loadBy = {};
        s.repairedAt = now;
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        std::string detail = "your game's state differed from the fight's on frame " + std::to_string(frame) + ": the server's copy sends its own";
        if (!blocks.empty())
            detail += " (blocks " + blocks + ")";
        send(s.peer, proto::kControl, proto::encode(proto::Repair{frame, detail}), true);
        log("lobby %s: DESYNC frame %u: %s's state differs from the copy's: repaired with the copy's state%s%s", l.code.c_str(), frame,
            s.name.c_str(), blocks.empty() ? "" : "; blocks ", blocks.c_str());
        diagEvent(l, "event=repair player=" + s.name + " frame=" + std::to_string(frame) + " blocks=" + blocks);
        const bool transferTooOld = m.transfer.active && m.inputs.firstMissing() > m.transfer.asked + kRepairMaxTransferAge;
        if (!(m.transfer.active && !m.transfer.complete && !m.transfer.unwanted) || transferTooOld)
            beginTransfer(m);
        return true;
    }

    void Server::takeOutOnDesync(Match &m, int si, uint32_t frame, const std::string &blocks)
    {
        Slot &s = m.slots[static_cast<size_t>(si)];
        if (s.gone)
            return;
        if (repair(m, si, frame, blocks))
            return;
        const Lobby &l = lobbies_[static_cast<size_t>(m.lobby)];
        if (s.peer)
            send(s.peer, proto::kControl,
                 proto::encode(proto::Desync{frame, "you were taken out of the match: your game went out of sync with the others on frame " +
                                                                std::to_string(frame) + " (the others play on; join again to play)"}),
                 true);
        log("lobby %s: DESYNC frame %u: %s's state differs from the others': taken out%s%s", l.code.c_str(), frame, s.name.c_str(),
            blocks.empty() ? "" : "; blocks ", blocks.c_str());
        diagEvent(l, "event=desync_out player=" + s.name + " frame=" + std::to_string(frame));
        // the one place an automatic way back in (drop-in) would be offered
        dropSlot(m, si, false);
    }
}
