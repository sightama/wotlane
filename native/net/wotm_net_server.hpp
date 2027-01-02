// ABOUTME: Netcode server (no game code): lobbies over TCP or WebSocket and lockstep matches over ENet or WebSocket, relaying inputs,
// ABOUTME: picking the delay from ping, comparing state hashes and dropping players. Used by wotm_server and the tests.
#pragma once

#include "wotm_child_process.hpp"
#include "wotm_copy_host.hpp"
#include "wotm_lockstep.hpp"
#include "wotm_monsters.hpp"
#include "wotm_net_clock.hpp"
#include "wotm_net_holdback.hpp"
#include "wotm_net_rttgate.hpp"
#include "wotm_net_pacewatch.hpp"
#include "wotm_net_diag.hpp"
#include "wotm_net_proto.hpp"
#include "wotm_net_scenezip.hpp"
#include "wotm_net_socket.hpp"
#include "wotm_net_visitors.hpp"
#include "wotm_net_voice.hpp"
#include "wotm_net_wslink.hpp"
#include "wotm_world_stages.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

struct _ENetHost;
struct _ENetPeer;

namespace wotm_net
{
    struct ServerConfig
    {
        uint16_t port = proto::kDefaultPort;   // TCP (lobby) and UDP (match) on the same number
        int lobbies = 16;                       // maximum lobbies open at the same time
        int maxPlayers = 8;                     // seats a lobby holds; the world up to proto::kMaxPlayers (Server::start)
        uint32_t forcedDelay = 0;               // 0: delay from ping (and re-picked during the match); otherwise fixed
        int paceMs = 500;                       // during a match, each player's round trip is sampled and its delay re-picked this often
        int startWaitMs = 1000;                 // once everyone arrives, measures ping for this long before starting
        int joinTimeoutMs = 90000;              // anyone who doesn't reach the match in this time is dropped (the game takes ~15 s to load)
        // quick rematch: a member whose page reloads (HELLO ... rejoin=1) stays a ghost this long, waiting for its REJOIN; a lobby left
        // with only ghosts lingers as long. At most `maxLingering` lobbies linger at once (they count against `lobbies`); past that,
        // a lobby left with only ghosts closes at once
        int lingerMs = 120000;
        int maxLingering = 4;
        // connections held at once (lobby, match, and browsers still in their handshake), in all and from one client address: each queues up
        // to LineSocket::kMaxQueued of sends the system can't take yet, and the e2-micro has about 480 MB
        // (docs/investigacoes/2026-12-02/server-sizing: 16 lobbies of 8 players, each with a lobby and a match connection, is 256)
        int maxConnections = 300;
        int maxConnectionsPerAddress = 16;
        int handshakeMs = 10000;   // a browser connection whose WebSocket handshake isn't done by then is closed
        int dropInputPercent = 0;               // test: discards this percentage of the input packets sent
        bool log = true;
        std::function<void(const std::string &line)> logSink;   // tests: also gets each line log prints (logging or not), as printed
        // public listing: with announceHost set, a thread announces this server to that master every announceEveryMs, with its lobby counts
        std::string announceHost;
        uint16_t announcePort = proto::kDefaultMasterPort;
        std::string name = "wotlane";           // the name shown in the master's list (letters, digits, - and _; up to 16)
        int announceEveryMs = 10000;
        // WebSocket listener for the browser version: /lobby carries the lobby lines, /match the match packets. 0 = off. It binds to
        // wsBind only: a web server in front of it (HTTPS) is the public entry
        uint16_t wsPort = 0;
        std::string wsBind = "127.0.0.1";
        // diagnostics: the pages' DIAG reports and the server's own per-player view are journaled and, with diagDir set, also appended to
        // one file per match there (wotm_net_diag.hpp); the files are rotated by age and by total size
        std::string diagDir;
        int diagKeepDays = 7;
        uint64_t diagMaxTotalBytes = 64ull << 20;
        uint64_t diagMaxFileBytes = 2ull << 20;
        int diagEveryMs = 5000;                 // during a match, the server's view of each player is written this often (0: never)
        std::function<void()> onDiagWrite;     // tests: runs inside each diag file write and counts as its time (a slow disk)
        int summaryMinSecs = 10;                // a match of two or more players that lasted this long gets lines in the day's summary file (the match's own file always has them)
        int kickBanMs = 60000;                  // a member the owner removed can't join that lobby again for this long
        // the global world: one server-owned lobby (code proto::kWorldCode) that exists from the start and never closes. It has no owner and
        // fixed settings (stage 9, no wins target, worldMods); its match starts by itself worldStartWaitMs after the first member joins
        // (at once with every seat taken) and, with nobody left, the next one is a fresh stage
        bool world = false;
        std::string worldMods = "glass,grow,kills";   // the world's modifiers, canonical list (wotm_modifiers.hpp): low health, growth per kill, kills and deaths counted
        std::string worldBuild;                 // the simulation id the world takes; "" = the first member's, until the world empties
        int worldStartWaitMs = 15000;
        // whether a world countdown starts with bots on: false seats only the humans unless the countdown starter turns bots on
        // (SET bots=1); true fills the empty seats with bots unless the starter turns them off
        bool worldBots = false;
        // a bots-off world fight seats every place and parks the free ones until a player takes one (MATCH park=1), so a joiner drops in
        // with no restart; only when every member knows it (proto::kWirePark), else the fight seats only the humans
        // (docs/investigacoes/2026-12-07/world-bots-off/README.md section 4)
        bool worldParkSeats = false;
        // the world's stage rotation: each fight lasts worldRotateMs (0: it never rotates and stays on its first stage), then everyone goes back
        // to wait and the next fight is on the next stage of worldStages (stock city numbers, wotm_world_stages.hpp); in the last worldVoteMs
        // of a fight the members vote (VOTE <stage>) and the city with most votes is next, ties and no votes going by the list's order
        std::string worldStages = wotm::worldstages::kDefaultCities;
        // stock stages whose level patch asks for the big map (wotm_world_stages.hpp; tools/bigmap_stages.py lists them from a mods folder):
        // only a client whose game has 128 MB (HELLO ram=128) may play or watch one; the world moves off one that nobody there can play
        std::string bigMapStages;
        int worldRotateMs = 600000;
        int worldVoteMs = 60000;
        // rate limit on bots-off restarts (at most one per worldRestartCooldownMs, whatever the fighter count); joiners during cooldown wait
        int worldRestartCooldownMs = 30000;
        // grace window after a bots-off restart: holds bots-off if the joiner leaves and waits for slow-reloading fighters before starting
        int worldRestartGraceMs = 20000;
        // a world member or watcher whose name did nothing for this long (no real input in a fight, no chat, vote or monster change since
        // it first joined) is taken out with IDLE while it is not in a running fight; 0: never
        int worldIdleMs = 30 * 60000;
        // monsters in a world fight (Server::worldMonstersFor: 8 to 16, capped by worldFightMonsters): past the seats, the game's own AIs,
        // nobody's seat. More than 8 needs the clients' big-fight tables (native/wotm_bigfight.hpp) and a pinned worldBuild; 16 puts 4
        // players and 12 AIs in the game
        int worldMonsters = 8;
        // monsters in a world fight on a big-map stage (bigMapStages) whose players all draw the server's copy (thin), 17 to 30: past
        // the seats, the game's own AIs, slots 16 to 29 on the past-16 tables (WOTM_PAST16 on the copy and on each player's game, which
        // only forms the fight to draw it). A player or a spectator whose game would run such a fight is refused while it lasts. 0: off
        // (the fight has worldMonsters). Needs a pinned worldBuild, as worldMonsters past 8 does
        int worldBigMapMonsters = 0;
        // seats in such a fight (worldBigMapMonsters) whose members all know seats past 16 (proto::kWireSeatsPast16), 17 to
        // proto::kMaxSeats and at most worldBigMapMonsters: past the world's seats, its AIs are seats too, bots a thin joiner that knows
        // them can take. While such a fight lasts, a client that does not know them is refused. 0: off (the world's seats, maxPlayers)
        int worldBigMapSeats = 0;
        // voice chat (wotm_net_voice.hpp): the server only relays the pages' signaling; the audio goes through a TURN relay and never peer
        // to peer, so players never see each other's addresses. With no turnSecret (the relay's use-auth-secret secret) voice is off.
        // turnUrls is the comma-separated list of turn: URLs the pages get; each VOICE on hands out a credential good for turnTtlS
        std::string turnSecret;
        std::string turnUrls;
        int turnTtlS = 600;
        // credentials minted per credential lifetime (turnTtlS), by one connection and by one client address (an IPv6 /64): coturn takes
        // each until it expires, with up to user-quota allocations, so these bound one visitor's share of total-quota
        int voiceMintsPerConnection = 3;
        // 8 is 4 players behind one address with their renewals; times coturn's user-quota (28) it stays under half its total-quota (500)
        int voiceMintsPerAddress = 8;
        int snapshotTimeoutMs = 15000;          // a donor that hasn't sent the whole state in this time is replaced by another member
        // a member being repaired (Server::repair) is taken out unless its game says it loaded the copy's state (Repaired) within this
        // long of the server having the whole state to send it, and its hashes from there match the room's (checkJoiner) within this long
        // of that: none of its hashes are checked until it says so, so a client that never takes the state in, never says so or sends no
        // hash after must not hold the check off
        int repairLoadMs = 20000;
        // minimum interval between Promote{kNoFrame} fresh-state requests from a demoted seat (~25 s; client pauses 30 s between retries)
        int promoteStateCooldownMs = 25000;
        int dropInLimitMs = 120000;             // a joiner whose seat is not its own this long after it joined is refused
        int wsCloseGraceMs = 2000;              // how long a refused/closing WebSocket, or refused TCP connection, drains peer bytes before hard close (avoids TCP RST)
        // spectators (docs/ONLINE.md "Watching a fight"): at most this many watchers per lobby; a watcher's inputs are relayed only once
        // they are spectateDelayMs old (0: as they arrive); a watcher whose acks fall watchBehindMs of frames behind the newest input
        // is dropped, so it never pins the input history; the last agreed state is kept stateCacheMs for the next watcher
        int spectators = 8;
        int spectateDelayMs = 0;
        int watchBehindMs = 15000;
        int stateCacheMs = 60000;
        // the server's own copy of every world fight (docs/investigacoes/2026-12-05/server-sim): the headless game (simExe, run on the ELF
        // simElf from the ELF's folder, reading the disc simIso), a spectator the server trusts: the first donor, the desync referee and
        // the source of the kills and deaths. Its output goes to simLogDir (the last two fights per lobby). simExe "": none
        std::string simExe, simElf, simIso, simLogDir;
        std::vector<std::string> simEnv;        // more of its environment, "NAME=value" (checks: WOTM_AIVSAI=1 as the members have, WOTM_STATEHASH)
        // the copy on another machine (docs/investigacoes/2026-12-07/on-demand-copy): with no simExe, a copy host (wotm_copy_host.hpp) that
        // proves this secret on the TCP lobby port runs each world fight's copy; with none connected a fight goes on without a copy. "": none
        std::string copySecret;
        // the copy hosts' own TCP port, on the internal address only (copyBind): the public lobby port takes no copy host. It holds
        // copyMaxConnections at once, closes one that has not proved itself in copyProofTimeoutMs, and after copyProofFailures wrong
        // proofs within copyProofWindowMs refuses every COPYHOST until the window passes. A proven host and the server each send a ping
        // every copyHostPingMs with nothing else to say; one that hears nothing for copyHostSilenceMs takes the other for gone. A copy
        // sent COPY KILL that its host never reports ended is given up copyKillWaitMs later (event=sim_abandoned)
        std::string copyBind;
        uint16_t copyPort = 0;
        int copyMaxConnections = 4, copyProofTimeoutMs = 5000, copyProofFailures = 5, copyProofWindowMs = 60000;
        int copyHostPingMs = copyhost::kPingMs, copyHostSilenceMs = copyhost::kSilenceMs, copyKillWaitMs = 10000;
        // on-demand copy VM waker (docs/investigacoes/2026-12-07/on-demand-copy): an executable script called detached as
        // `<script> start` when a world seat sends real input (a press, a stick moved) while no copy host is connected (at most once per
        // copyWakeCooldownMs, backed off to copyBudgetBackoffMs after budget-exhausted); a join, a watch or a fighter on the neutral pad
        // never wakes it. `<script> stop` copyIdleSleepMs after the last real input, whoever is still in the world, and
        // `<script> enforce` every copyBudgetCheckMs while a copy host is connected (stops the VM once monthly budget is reached; the
        // month's use it reports raises a budget alert at 50% and at 80%). "": off
        std::string copyWake;
        std::vector<std::string> copyWakeEnv;   // extra "NAME=value" for the wake script (tests)
        int copyWakeCooldownMs = 60000, copyIdleSleepMs = 15 * 60000, copyWakeTimeoutMs = 45000;
        int copyBudgetCheckMs = 5 * 60000, copyBudgetBackoffMs = 60 * 60000;
        // tests: called in place of starting the process, with the environment it would get ("NAME=value"); false: it could not start
        std::function<bool(const std::vector<std::string> &env)> simStart;
        // the longest a frame every member has hashed waits for the copy's hash; past it the copy (booting late, or its game slower than
        // the room) is out and the members' quorum judges
        int copyBehindMs = 5000;
        // --copy-stall-keeps-seats: a copy whose hash is copyBehindMs late is only late (it referees no more until it catches up, keeps
        // drawing and donates nothing) and is out once late for copyLostMs; when it leaves, the seats whose game runs (a stream-first
        // joiner, a demoted member) stay and run it once they say so, and only the seats that have no game (thin players) go with it
        bool copyStallKeepsSeats = false;
        int copyLostMs = 20000;
        // --state-at-fight: a stream-first joiner's state is asked once its game is at the fight (its first sample), not when it joins:
        // the state does not share the joiner's line with the stage's load, and its game catches up from a fresher frame
        bool stateAtFight = false;
        // --copy-restart: when the copy leaves a world fight and another can start (a copy host connected, or a local copy), the server
        // starts one at once from a member's state (Server::kCopyRestarts times a fight at most), and the thin seats (spectators and
        // players) wait for its drawing for copyLostMs from the first copy leaving; past that they go
        bool copyRestart = false;
        // thin spectators (docs/investigacoes/2026-12-06/thin-client): with the server's copy, a spectator at proto::kWireThin that said
        // HELLO thin=1 gets the copy's drawing (proto::ScenePart, the newest frame its connection can take) instead of the inputs, and
        // runs no game during the fight; the copy records it (WOTM_THIN_STREAM=1)
        bool thinStream = false;
        // with thinStream: a thin client on a WebSocket gets a frame only while what its connection already carries is not late by more
        // than thinPaceLateMs past that connection's base round trip (wotm_net_sendlag.hpp, from the pings after each frame): a slow link
        // gets fewer frames instead of older ones, and its seals do not wait behind seconds of frames. ENet clients as before
        bool thinPace = false;
        int thinPaceLateMs = 80;
        int thinSpectators = 2;   // at most this many thin spectators per fight (each costs the server a frame of drawing a frame)
        // the server clock (docs/investigacoes/2026-12-06/server-clock): world fights with the server's copy run on the server's frames,
        // sealed at their deadlines with the inputs that came (wotm_net_clock.hpp); nobody waits for anybody. Members below
        // proto::kWireClock get today's lockstep. clockStartWaitMs: the frames start moving once every member's game ran its first
        // fight frame (Server::tickClock), or this long after the start without the late ones (one slow device holds nobody back);
        // clockStartTimeoutMs: a member whose game has not run its first fight frame this long after the start is taken out;
        // clockBehindMs: a member whose inputs trail the sealed frames by this much is taken out, not in the first clockGraceMs after
        // both the frames moving and its own first frame
        bool serverClock = false;
        int clockStartWaitMs = 3000, clockStartTimeoutMs = 20000, clockBehindMs = 5000, clockGraceMs = 10000;
        // a world fight on the clock with one human seat and nobody watching (the server's copy is nobody) holds up nobody, so the clock
        // waits for that member (Server::loneSeat): its first fight frame as its game's connection, while its page lives, up to loneLoadMs
        // (below), then no frame is sealed before its proposal, so it never falls
        // behind and the fight runs at its pace; a game that stops for good (nothing proposed for loneGoneMs) is taken out. A second
        // human ends it: the frames keep the fight's pace from then, the formerly lone member is judged after its grace, the copy is
        // asked for at once, and a member behind with no copy to stream it is taken out no sooner than copyChanceMs after the arrival
        int loneGoneMs = 60000, copyChanceMs = 40000;
        // the two waits of a world match's only human, each up to loneLoadMs from its own start (its phase's start, or the moment the member
        // is alone again; a whole city's download on a slow line takes minutes): for its
        // game's connection past joinTimeoutMs (a page still downloading the game), then for its first fight frame (the page loading the
        // stage); both while the member's lobby link answers pings (silent for lobbySilenceMs, counted from the later of its last pong and
        // the wait's start: a page that died without closing it). The world's time stands still meanwhile (no vote, no rotation). A second
        // human ends either wait: the member still loading gets clockStartTimeoutMs from then (before the start, within loneLoadMs)
        int loneLoadMs = 300000, lobbySilenceMs = 15000;
        // --private-clock: with serverClock, a private lobby's match runs on the clock too (its members all at proto::kWireClock), so one
        // friend's bad link lags only that friend; a member taken out for falling behind leaves its seat neutral (no bot takes it)
        bool privateClock = false;
        // on the private clock, how long a member may stay behind the server's frames before it is taken out, in place of clockBehindMs:
        // a stage reloaded mid-match (REBUILD LEVEL) stops a slow device's game that long, and lockstep waited for it; a private seat has
        // no bot to take it, so the member behind slows nobody else (its seat repeats its last input until then)
        int clockLoadMs = 20000;
        // --clock-own-start: on the clock each member starts at its own delay (clock::adviseDelay of its own round trip) instead of the
        // farthest member's, and its delay advice waits for its own first second only, not every member's (Server::pace): a far or slow
        // member's start costs the others nothing
        bool clockOwnStart = false;
        // a fight on the server clock tells its members (MATCH rbk) how many frames their rollback may wait to correct a prediction wrong
        // only in the sticks, the mouse or the camera settings (wotm_prediction.hpp correctNow): 1 to 3, 1 not at all
        int rollbackDefer = 1;
        // tests only (--test-drop-promote): ignore Promote so stream-first clients exercise the PromoteRetry -> stayThin fallback
        bool dropPromote = false;
        // tests only (--test-step-at <frame>): a private match on the clock that can switch (#124) drops to 30 Hz once its sealed frames
        // reach this one, whatever its members' rate (the native determinism check of the switch); 0: never
        uint32_t testStepAt = 0;
        // --no-step-switch: a private match on the clock keeps 60 Hz even when a member's game cannot hold it (#124 off; the browser A/B
        // that measures what the switch does, with the clock on in both arms)
        bool stepSwitch = true;
    };

    // ServerConfig::stateAtFight: what a stream-first joiner whose game reached the fight does about its state (Server::askStateAtFight),
    // given the room's transfer, the first frame its inputs reach (`floor`: its ThinStart) and whether a kept state is still being sent
    // to someone. Share: the transfer on its way is of a frame it reaches; Kept: the kept state is; Wait: one of an earlier frame ends
    // first (a kept one in use is not cut off under its takers); Begin: a new transfer, also in place of one on its way that nobody
    // waits for any more (Transfer::unwanted), which a stream-first join does not share either (Server::attachJoiner)
    enum class AtFightAsk { Wait, Share, Kept, Begin };
    struct TransferView
    {
        bool active = false, complete = false, cached = false, unwanted = false;
        uint32_t asked = 0;
    };
    inline AtFightAsk atFightAsk(const TransferView &t, uint32_t floor, bool keptInUse)
    {
        if (t.active && t.unwanted && !t.complete)
            return AtFightAsk::Begin;
        if (t.active)
            return !t.complete && t.asked >= floor ? AtFightAsk::Share : AtFightAsk::Wait;
        if (t.cached && t.asked >= floor)
            return AtFightAsk::Kept;
        return t.cached && keptInUse ? AtFightAsk::Wait : AtFightAsk::Begin;
    }

    class Server
    {
    public:
        explicit Server(ServerConfig c);
        ~Server();
        Server(const Server &) = delete;
        Server &operator=(const Server &) = delete;

        bool start(std::string &err);
        // services the lobby and the match; waits up to `ms` for traffic
        void poll(int ms);
        // nobody connected (no lobby connection, native or browser; no browser on /match, handshake pending or done; no ENet peer)
        // and no match running: the only timers left to tick are the ghosts' expiry and the archive's pruning (bans and other stamps
        // are only compared with the clock when traffic comes), so the loop can wait longer for traffic
        bool idle() const;
        // today's visitor count as the journal shows it; only while poll() is not running
        std::string visitorSummary() const { return visitors_.summary(); }
        // how long wotm_server lets each poll wait: kIdleWaitMs while idle (incoming traffic still wakes it at once), else kBusyWaitMs
        static constexpr int kIdleWaitMs = 100, kBusyWaitMs = 5;
        static constexpr uint32_t kStateReports = 5;   // per match: a difference that stays is logged a few times, not every 32 frames
        // tests: added to every round trip measured (to move the delay during a match); with a seat, only to that seat's member's
        void setTestRtt(uint32_t ms, int seat = -1) { testRttSeat_ = seat, testRttMs_ = ms; }

    private:
        using Clock = std::chrono::steady_clock;
        static constexpr uint32_t kNoFrame = 0xFFFFFFFFu;

        struct Conn
        {
            std::unique_ptr<LineLink> link;   // TCP or WebSocket
            bool hello = false;
            std::string build;
            bool halfRate = false;   // HELLO hz=30: the device can't compute 60 game frames a second (a phone); its matches run at 30 Hz
            bool rejoin = false;     // HELLO rejoin=1: a page that reloads after a match; it gets a TOKEN and becomes a ghost when it drops
            int wire = 0;            // HELLO wire=<n>: the additive wire level it knows (proto::kWire); nothing newer goes to it
            bool thin = false;       // HELLO thin=1: the device only draws (ServerConfig::thinStream); as a spectator it gets the copy's drawing
            // HELLO promote=1 (proto::kWireStreamFirst): a device that runs the game and, joining a fight in progress, starts on the stream
            bool promote = false;
            // HELLO demote=1 (proto::kWireStreamFirst): its game, behind the clock, switches to the copy's stream of its seat (Demote)
            bool demote = false;
            bool repair = false;     // HELLO repair=1: its game can load the copy's state mid-fight (a repair after a desync, Server::repair)
            int ramMb = wotm::worldstages::kDefaultRamMb;   // HELLO ram=<MB>: its game's RAM; a big-map stage needs 128 (none: 64)
            std::string token;       // its current REJOIN token (TOKEN line), "" without rejoin
            bool watcher = false;    // WATCH: a member of its lobby that only watches (no seat, no vote, no species)
            bool copyHost = false;   // proved ServerConfig::copySecret (Server::copyHost_): only copy lines, never a member
            std::string copyNonce;   // the challenge it was sent (COPYCHALLENGE), "" before COPYHOST
            std::string copyHostNonce;        // the one it sent (COPYHOST)
            bool onCopyPort = false;          // came in on the copy port (ServerConfig::copyPort): copy lines only
            Clock::time_point acceptedAt{}, copyHeard{}, copySent{};   // when it came; a proven host's last line each way
            copyhost::Session copySession;    // the MACs of a proven host's lines
            int lobby = -1;
            std::string name;
            std::string address;   // where it connects from (proto::clientAddress), "" if unknown; never logged or sent
            std::string country;   // its country as Cloudflare says it (a browser's CF-IPCountry), "" if unknown; logged in the diag's join
            std::string path;      // how the connection reached the server (proto::resolveVia): "direct" (the hostname that skips Cloudflare), "proxied", "fallback" (meant direct, came through Cloudflare), "" if unknown
            proto::Pick pick;   // monster and skin for the next match
            Clock::time_point chatWindow{};   // start of the current chat window and the lines sent in it
            int chatLines = 0;
            Clock::time_point diagWindow{};   // the same for DIAG reports
            int diagLines = 0;
            bool voice = false;           // in its lobby's voice chat (VOICE on); members that never said so get no VOICE line
            voice::Bucket voiceSignals;   // its VOICE lines' rate limit
            std::vector<Clock::time_point> voiceMintTimes;   // its credentials minted within the last turnTtlS
            // what the page last said about how this device runs a match (HEALTH): its own frames a second, ms of work per frame, game Hz,
            // and whether its browser draws WebGL in software (graphics acceleration off)
            bool softwareGl = false;
            bool hasHealth = false;
            double healthFps = 0, healthWorkMs = 0;
            int healthHz = 0;
        };

        // a browser in a match (WebSocket /match)
        struct WsPeer
        {
            std::unique_ptr<WsLink> link;
            void *data = nullptr;   // the match's (lobby, slot), as ENet's peer->data
            Clock::time_point lastPing{};
        };
        // a refused/closing WebSocket draining incoming bytes until peer EOF or deadline (avoids TCP RST on Windows)
        struct ClosingWs
        {
            std::unique_ptr<WsLink> link;
            Clock::time_point deadline{};
        };
        static constexpr size_t kMaxClosingWs = 256;
        // the same for a refused plain-TCP connection (a lobby or copy-port client told "busy"): its last line goes out, then it drains
        struct ClosingTcp
        {
            std::unique_ptr<LineSocket> link;
            Clock::time_point deadline{};
        };

        // a match connection: ENet (native) or WebSocket (browser)
        struct PeerRef
        {
            _ENetPeer *enet = nullptr;
            WsPeer *ws = nullptr;
            explicit operator bool() const { return enet || ws; }
            bool operator==(const PeerRef &o) const { return enet == o.enet && ws == o.ws; }
        };

        // a seat of the match (Match::slots), or a spectator (Match::watchers: the same bookkeeping with no seat; `watcher` set)
        struct Slot
        {
            std::string token, name;
            PeerRef peer;
            bool joined = false, gone = false;
            // a spectator: gets every seat's inputs and sends acks and hashes only; never in the delay, the holdback, the hash quorum
            // or the donor choice. `joiner` on a watcher means it came mid-fight and gets the room's state first
            bool watcher = false;
            // the server's own copy of the fight (a watcher the server made, Match::referee): the first donor, the desync referee, the
            // only Score heard
            bool referee = false;
            // the server's copy started in a running fight (its host connected after the fight began): it takes a member's state as a
            // watcher joining mid-fight does, and becomes the referee (`referee`, Match::referee) once kJoinerChecks of its hashes
            // close to the room's newest held the room's (Server::checkWatcher)
            bool lateCopy = false;
            // the copy's state came from a member (lateCopy, kept once it referees): its Score is never heard, since its kills and
            // deaths grew from what a lone member could have made up
            bool memberState = false;
            // a copy started mid-fight took a trusted state (Match::Transfer::trusted): only then may it referee. One member's state
            // while others vote would let that member's hidden difference outrank their majority
            bool stateTrusted = false;
            // a thin spectator (ServerConfig::thinStream): it gets the copy's drawing of the seat it follows (sceneSeat; seat 0's until
            // the copy draws that one), never inputs (its `need` stays kNoFrame, so it holds no input back and is never behind), and no
            // state. sceneOut: the frame of drawing going to it, packed against the one it got before of the same seat (scenePack, of
            // packSeat), a part at a time as its connection takes them (scenePart: the next); sceneFrame that frame's number
            bool thin = false;
            uint8_t sceneSeat = 0, packSeat = 0xFF;
            uint8_t wire = 0;   // the match connection's wire level as it said it (proto::WireLevel; 0: none said, below kWireWideSeats)
            std::shared_ptr<scenezip::Packer> scenePack;
            std::vector<std::vector<uint8_t>> sceneOut;
            size_t scenePart = 0;
            uint32_t sceneFrame = 0xFFFFFFFFu;
            // a thin seat taken mid-fight gets none of the copy's drawing until its first sample: till then its game loads the stage and
            // cannot draw, and the frames would only share its line with that download
            bool sceneHeld = false;
            // ServerConfig::stateAtFight: a stream-first joiner whose state is asked once its game is at the fight, until it is asked
            // (askStateAtFight: once per join); stateFloor is its first input frame (its ThinStart), the oldest state it can run from
            bool asksAtFight = false;
            uint32_t stateFloor = 0;
            std::string config;              // a watcher's config hash, checked against the fight's once that is known
            // a world seat under the game's AI: nobody's (gone), and the server makes its inputs (bot inputs) up to the room's newest
            bool bot = false;
            // a late joiner's seat, from the reservation until it has taken the seat over and its state has passed the check against
            // the room's: it waits on nobody's account, and nothing it does reaches the room (a failure drops the joiner alone)
            bool joiner = false;
            Clock::time_point reservedAt{};
            uint32_t ownFrom = 0;            // the frame its own seat's inputs become its own (frames before it are sent to it: a joiner's)
            uint32_t stateSent = 0;          // a joiner: bytes of the room's state sent to it (Match::Transfer)
            bool hasState = false;           // a joiner: the whole state was sent to it
            // a stream-first joiner (Conn::promote): seated as a thin player, its game takes the state all the same and catches up
            // hidden; its Promote makes the seat one that runs the game, a joiner again until its hashes match the room's (checkJoiner)
            bool promote = false;
            uint32_t promotedFrom = 0;   // the frame it promoted at: only its hashes from there check it (checkJoiner)
            // its client can play on the stream (HELLO demote=1 at proto::kWireStreamFirst): behind the clock it is demoted (to a thin
            // player's seat, still promotable) instead of taken out; demoted again within kRedemoteMs of the last time (demotedAt) it
            // stays on the stream for the rest of the fight (promote stays false)
            bool streamable = false;
            int helloWire = 0;   // its lobby connection's wire level (HELLO wire=, Conn::wire)
            bool stepSeen = false;   // it said StepSeen for the match's Step (#124): until then it is held back from the switch frame
            Clock::time_point demotedAt{};
            Clock::time_point promoteStateAt{};   // last accepted Promote{kNoFrame} fresh-state request for this demotion
            unsigned promoteStateRetries = 0;     // Promote{kNoFrame} count for this demotion (capped at kMaxPromoteStateRetries)
            // its client can take the copy's state mid-fight (Conn::repair): a desync against the copy repairs it (Server::repair),
            // once per kRepairMs (repairedAt), and `repairing` until its hashes match the room's again (checkJoiner). Until its game says
            // it loaded the copy's state (Repaired) none of its hashes are checked (checkFrom kNoFrame): its game sends its diverged state's
            // meanwhile; then those of frames from the state's (repairFrame, the frame of the state sent to it) are. One still repairing at
            // `loadBy` (ServerConfig::repairLoadMs after the server had the whole state to send it, then after its Repaired) is taken out
            bool repairable = false, repairing = false;
            Clock::time_point repairedAt{}, loadBy{};
            uint32_t checkFrom = 0, repairFrame = 0;
            // its state hashes for frames before this go to the joiner's check (checkJoiner), not the room's (kNoFrame: all of them)
            uint32_t hashFrom = 0;
            std::map<uint32_t, uint64_t> joinerHashes;   // a joiner's hashes waiting for the room's
            int hashesMatched = 0;
            uint32_t matchedThrough = 0;     // the frame of its last matched hash: a check counts only a later frame
            bool checked = false;            // a hash of its matched the room's (matchedThrough is its newest)
            Clock::time_point readyHeldLoggedAt{};   // when the last "ready ... not seated yet" line was logged
            uint32_t lastHash = 0;           // the frame of its last hash
            bool halfRate = false;           // the device can't compute 60 frames a second (a phone): the last pick as a donor
            bool away = false;               // the game is in the background (Away); only changes are passed on
            // it missed snapshotTimeoutMs as a donor: never asked for the state again this fight (its seat's next holder may be), so
            // joiners that keep coming do not renew its exemption from the clock (sendingState)
            bool noDonor = false;
            std::vector<uint32_t> need;   // per player, the first frame this client doesn't have yet
            std::vector<uint32_t> sent;   // per player, the first frame not sent to this client yet
            uint32_t lastAckOwn = 0;
            proto::RttWindow rtt;            // recent round trips (sampled every paceMs)
            RttGate rttGate;                 // which of them count after a state transfer on its connection (#590)
            uint64_t pongsSeen = 0;          // its WebSocket's pongs the gate has been told of
            uint32_t advised = 0;            // the delay last sent to this player (Start or Pace)
            uint32_t path = 0;               // the delay its round trips call for, before the rollback cut (advised = path less the cut)
            uint32_t budget = 0;             // rollback: the frames this PC can run past its newest confirmed input (Window; 0: none)
            bool warmedUp = false;           // ServerConfig::clockOwnStart: its game played its own first second past the start (pace)
            Clock::time_point lastSend{};
            bool dirty = false;
            // how this player's input packets arrived since the last diagnostics line (Server::diagTick), and how many the server sent it
            struct InputWindow
            {
                uint32_t packets = 0, behindSamples = 0, behindMax = 0, outPackets = 0;
                uint32_t holdBehindMax = 0;   // the most frames the Holdback judged it behind by (holdbackTick)
                double gapSumMs = 0, gapMaxMs = 0, behindSum = 0;
            } window;
            Clock::time_point lastInput{};
            std::string country;               // the member's country (Conn::country), for the match summary
            std::string via;                   // Conn::path
            bool viaWebSocket = false;         // how it reached the match, kept after the peer is gone
            Clock::time_point endedAt{};       // when it left the started match
            Clock::time_point seatedAt{};      // a joiner: when its seat became its own (its summary counts from there)
            diag::PlayerSummary stats;         // its match in numbers, written when the match ends (Server::writeSummaries)
            // per player, the first frame to send next: what the client lacks, except that a WebSocket (reliable and ordered) delivers
            // everything sent, so nothing goes twice (a silent browser isn't sent the same frames every tick until its buffers fill)
            uint32_t sendFrom(size_t player) const { return peer.ws ? std::max(need[player], sent[player]) : need[player]; }
        };

        struct Match
        {
            Match() { std::fill(std::begin(sceneFrame), std::end(sceneFrame), kNoFrame); }
            int lobby = 0;
            std::vector<Slot> slots;
            std::vector<Slot> watchers;    // the spectators (Slot::watcher); one that left stays `gone` (its index tags its peer) and is reused
            std::string config;            // config of the first to join: everyone must match it
            std::string refusal;           // the first seat refused (other build or settings): the match never starts
            bool started = false, desynced = false, paceWarmedUp = false;
            uint32_t delay = 0;
            int step = 1;                  // fields per game frame (proto::matchStep): a frame lasts proto::frameMs(step)
            // what the MATCH line said, per seat and for all: a late joiner boots with the same (its own seat and token aside)
            std::vector<std::string> monsters;
            uint32_t seed = 0;
            std::string bots;              // the seats the AI held at the start, "" for none
            bool dropIn = false;           // a world fight whose members all know drop-in (proto::kWireDropIn): 8 seats, bots, mid-fight joiners
            bool botsOff = false;          // world fight started with bots off (SET bots=0): humans only, mid-fight JOIN restarts on the same city
            // a bots-off fight with parked seats (ServerConfig::worldParkSeats): every place seated, the free ones parked, joiners drop in
            bool parked = false;
            int gamePlayers = 4;           // the game's players, seats 1 to n (4; a parked fight's: proto::parkedGamePlayers)
            bool past16 = false;           // past 16 monsters (ServerConfig::worldBigMapMonsters): only games that draw take part
            // its stage's big-map version (MATCH bigmap=1, the copy's WOTM_BIGMAP=1): a world fight on a --bigmap-stages city. Every
            // game plays the stock version without it (wotm_bigmap.hpp choose), so this one value decides for the players and the copy
            bool bigMap = false;
            bool restartsOnJoin() const { return botsOff && !parked; }
            bool halfRate = false;
            InputTimeline inputs{0, 0};
            // blocks: the 256 block hashes of the lower 32 MB, when sent, then (newer builds) the 256 of the RAM above it in use
            struct SlotHash { uint64_t hash = 0; std::vector<uint64_t> blocks; };
            uint32_t stateReports = 0;     // report-only differences of the RAM above 32 MB logged so far (at most kStateReports)
            std::map<uint32_t, std::vector<std::optional<SlotHash>>> hashes;
            Clock::time_point created{}, allJoined{}, lastPace{}, lastDiag{}, lastBehind{}, lastHoldback{};
            Clock::time_point startedAt{};   // when the match started (the frames began), for its summaries
            // the last ping to a world match's only human while it loads (Server::lonePageSilent), when this wait began (the page's
            // silence counts from then at the latest), and when a second human came to that world while its game connects
            Clock::time_point lonePingAt{}, loneWaitSince{}, secondHumanAt{};
            // the last poll that pushed the world's time back while its only human loads (Server::tickWorldRotation)
            Clock::time_point loneWaitTick{};
            // the wait for a world match's only human while it loads (Server::updateLoneWait, each poll): none applies, it is waited
            // for (the world's time stands still, no vote, the clock holds), or it is over (its page went silent, or loneLoadMs passed)
            enum class LoneWait : uint8_t { none, waited, over };
            LoneWait loneWait = LoneWait::none;
            Holdback holdback;             // takes out a member who holds the started match back (away, or the one everyone waits on)
            PaceWatch paceWatch;           // who holds the match back right now, for a note on the pages (never changes the match)
            PaceWatch::Note held;          // what the pages were last told
            bool allJoinedSet = false;
            // the room's state on its way to the joiners: two members (the donors; one when only one can) save it at frame `asked` and
            // send it in parts, and the bytes two of them sent alike go on to every joiner waiting for it (a state comes from another
            // player's machine: one member's word alone is taken only when nobody else can give it); the inputs from `asked` on are kept
            // until the joiners have them
            struct Transfer
            {
                struct Copy
                {
                    int donor = -1;
                    uint32_t total = 0;
                    std::vector<uint8_t> bytes;
                    bool complete = false;
                };
                bool active = false, complete = false;
                std::vector<Copy> copies;  // what each donor asked has sent
                uint32_t asked = 0, frame = 0, total = 0;
                std::vector<uint8_t> bytes;   // the state agreed on
                Clock::time_point askedAt{};
                Clock::time_point reachedAt{};   // when the room's inputs reached `asked` (every donor could run it): a donor's time counts from there
                std::vector<int> tried;    // donors that failed this joiner set, not asked again
                // once everyone waiting has the state it stays here (with the inputs from its frame) for ServerConfig::stateCacheMs, so
                // the next watcher costs the donors nothing; a joiner always gets a fresh one (its seat must be checked against the live room)
                bool cached = false;
                // a state the server's copy may referee from: two donors sent it alike, the copy sent it, or its one donor was the only
                // member voting (settleTransfer)
                bool trusted = false;
                bool unwanted = false;   // still on its way with nobody waiting (they left): it runs on for a watcher, never a joiner
                Clock::time_point cachedAt{};
            } transfer;
            std::map<uint32_t, uint64_t> agreed;   // the state hash every member sent for a frame (the last few hundred), for joiners
            // the server's own copy (ServerConfig::simExe): its index in `watchers` (-1: none, or it is out), the hashes it sent for the
            // frames not judged yet, its process (none when ServerConfig::simStart stands in) and every change of the kills and deaths
            // it reported, in frame order (a seat's holder is counted from the frames it held the seat)
            int referee = -1;
            std::map<uint32_t, SlotHash> refereeHashes;
            // ServerConfig::copyStallKeepsSeats: the copy's hash was copyBehindMs late (since refereeLateSince): the frames are judged
            // without it until a hash of its comes for a frame not judged yet; copyGoneAt: when it left, the seats it drew that run a
            // game kept (they have copyLostMs to say they run it)
            bool refereeLate = false;
            Clock::time_point refereeLateSince{}, copyGoneAt{};
            // the members that held the hash agreed on each frame judged while the copy was late: two or more corroborate it, so a
            // copy that comes back with another state is out; one alone does not, and the copy's state stands (Server::onHash)
            std::map<uint32_t, std::vector<int>> lateHolders;
            // ServerConfig::copyRestart: the copies started again so far, and whether the thin seats wait for one (the next tick starts it)
            int copyRestarts = 0;
            bool copyRestartDue = false, copyRestarting = false;
            uint32_t refereed = 0;   // the frames whose hashes the copy's decided (logged when it leaves the fight)
            // the frames every member has hashed that wait for the copy's hash, and since when (the oldest one's wait is the copy's lag)
            std::map<uint32_t, Clock::time_point> refereeWaits;
            bool rejudge = false;   // the copy left the fight outside checkHashes: the frames that waited for it are judged on the next tick
            // the members being repaired wait for the late copy's state (no member can send it): the transfer begins on the tick the copy
            // caught up, or left (ServerConfig::copyStallKeepsSeats)
            bool transferWaitsForCopy = false;
            // since the last diagnostics line: how long the frames every member had hashed waited for the copy's (event=copy_view)
            struct CopyWait
            {
                double sumMs = 0, maxMs = 0;
                uint32_t frames = 0;
            } copyWait;
            std::unique_ptr<Process> copy;
            // the copy's drawing (ServerConfig::thinStream), by seat: its parts arriving, and the newest whole frame (sceneFrame
            // kNoFrame: none yet); and the seats thin spectators follow, as the copy was last told (sceneSeats, sent to the referee slot
            // sceneSeatsTo)
            proto::SceneAssembly sceneIn[proto::kMaxSeats];
            uint32_t sceneFrame[proto::kMaxSeats];   // (Match(): kNoFrame for every seat)
            std::shared_ptr<const std::vector<uint8_t>> scene[proto::kMaxSeats];
            // a copy numbers its frames of drawing by its own count from 1: one that referees after another (ServerConfig::copyRestart)
            // has them numbered from past the newest frame the last one's went out as (sceneBase, set from sceneTop), so the numbers a thin
            // client gets only grow
            uint32_t sceneBase = 0, sceneTop = 0;
            uint32_t sceneSeats = 0;
            int sceneSeatsTo = -1;
            uint8_t sceneSeatsWire = 0;   // and the wire level that copy had said then
            std::vector<proto::Score> scores;
            // the server clock (ServerConfig::serverClock): `inputs` holds the sealed frames only, what members send waits in `proposals`
            struct ClockState
            {
                bool on = false;
                bool moving = false;                       // frames are being sealed, from t0
                Clock::time_point t0{}, movingSince{};     // frame F is sealed at t0 + (F + 1) frame periods
                uint32_t sealed = 0;                       // the first frame not sealed yet
                std::vector<clock::Proposals> proposals;   // per seat
                std::vector<PadState> last;                // per seat: its newest sealed input (the history may already be trimmed)
                std::vector<clock::Slack> slack;           // per seat: how early its proposals come
                std::vector<clock::Pace> pace;             // per seat: whether its game keeps the sealed frames' pace (its slack counts only then)
                std::vector<clock::RateWatch> rate;        // per seat: whether its game cannot hold the frame rate (#124)
                // #124: a private match drops to the game's 30 Hz mode (stepTo fields a frame) from stepFrom, once a member's game cannot
                // hold 60 (Server::switchToHalfRate); kNoFrame: it has not. Down only, once a match
                uint32_t stepFrom = 0xFFFFFFFFu;
                int stepBefore = 0, stepTo = 0;
                std::vector<clock::DelayAdvice> advice;    // per seat: its delay from its own path and its slack
                // per seat: since when its inputs (proposed or acknowledged) trail the sealed frames by more than clockBehindMs ({}: not)
                std::vector<Clock::time_point> behindSince;
                // a member's game ran its first fight frame once its proposals reach `firstRan` (Server::tickClock); per seat, since
                // when ({}: not yet)
                uint32_t firstRan = 0;
                std::vector<Clock::time_point> ranSince;
                // the seat of the fight's one human while it is alone (Server::loneSeat; -1: not alone), since when its proposals have not
                // moved past loneNext (ServerConfig::loneGoneMs), when the lone state last ended (a member still loading counts its start
                // limit from then), and until when a member behind waits for the copy asked for at that end (ServerConfig::copyChanceMs)
                int lone = -1;
                uint32_t loneNext = 0;
                Clock::time_point loneMovedAt{}, loneEndedAt{}, copyChanceUntil{};

                // a seat's next holder starts with nothing of the previous one's: no proposals (so no ack of them), slack or delay; the
                // seat stays the bot's until its takeover, which starts its grace (Server::onReady)
                void resetSeat(size_t i)
                {
                    proposals[i] = clock::Proposals{};
                    slack[i] = clock::Slack{};
                    pace[i] = clock::Pace{};
                    rate[i] = clock::RateWatch{};
                    advice[i] = clock::DelayAdvice{};
                    behindSince[i] = {};
                    ranSince[i] = {};
                }
            } clock;
        };

        struct Lobby
        {
            bool open = false;             // slot in use (created, and has someone in it or is in a match)
            std::string code, name, password;
            int host = -1;                 // owner's index in conns_
            std::string stage = "1";       // a stock stage number or a saved map's id (proto::validStage)
            int wins = 0;
            std::string mods;              // gameplay modifiers, canonical list (wotm_modifiers.hpp); "" = none
            bool watch = true;             // SET watch=0|1 (owner): whether WATCH is taken
            std::vector<int> members;      // indices into conns_ (fighters and watchers; Conn::watcher tells them apart)
            std::string build;
            std::unique_ptr<Match> match;
            Clock::time_point lastPings{};   // the last PINGS line sent to the members
            std::string diagFile;            // where this lobby's diagnostics go: its own file, then its match's
            struct Ban { std::string name, address; Clock::time_point until; };   // address "" = unknown: the name alone
            std::vector<Ban> bans;           // members the owner removed, by name, until the time given (the lobby's own: gone when it closes)
            // members whose page went away (rejoin=1): kept until `until` for their REJOIN, not listed in MEMBERS; an owner's ghost keeps
            // the lobby's ownership from passing on
            struct Ghost { std::string name, token, address; proto::Pick pick; bool owner = false; Clock::time_point until; };
            std::vector<Ghost> ghosts;
            bool voiceOff = false;           // the owner turned voice off for the lobby (SET voice=0)
            bool world = false;              // the server-owned global world (ServerConfig::world)
            Clock::time_point worldStartAt{};   // when its match starts (valid while members wait and no match runs)
            bool worldCounting = false;
            int worldStarter = -1;              // the fighter that started the countdown (may toggle SET bots=0|1 while waiting; -1 after a restart)
            bool worldBotsOff = false;          // bots off for this countdown (!worldBots, or SET bots=0): seat only the humans, restart on mid-fight JOIN
            bool worldRestarted = false;        // true after a bots-off restart until the world empties past grace: locks bots off
            Clock::time_point worldLastRestart{};        // enforces worldRestartCooldownMs between restarts whatever the fighter count
            Clock::time_point worldRestartGraceUntil{};  // holds bots-off and waits for worldReturning before starting a restarted fight
            std::set<std::string> worldReturning;        // names of fighters from the restarted fight still reloading
            std::vector<int> worldQueuedJoiners;         // fighters waiting in the lobby for the restart cooldown to expire
            std::map<std::string, std::string> worldSavedVotes;   // votes kept by player name across a restart
            Clock::time_point worldLastLine{};   // the last WORLD line sent
            Clock::time_point worldEndsAt{};     // when the fight rotates (set when its match is made; valid while a match runs)
            wotm::worldstages::Vote worldVote;   // the members' votes for the next stage, by connection index (leaveLobby takes a leaver's back)
            bool worldRotating = false;          // the fight is being taken apart: no WORLD line says anything about it until the world starts over
        };

        void log(const char *fmt, ...);
        void acceptAndReadLobby();
        // the connections held (lobby links, browsers' match links and handshakes), and those from one client address ("": none counted)
        size_t connections() const;
        size_t connectionsFrom(const std::string &address) const;
        static constexpr const char *kServerBusy = "ERROR server-busy too many connections right now; try again in a minute";
        Conn &addConn(std::unique_ptr<LineLink> link, bool halfRate = false, std::string address = {}, std::string country = {});   // halfRate: a phone (its WebSocket User-Agent)
        void handleLine(int c, const std::string &line);
        void createLobby(int c, const std::vector<std::string> &w);
        void joinLobby(int c, const std::vector<std::string> &w);
        void setLobby(int c, const std::vector<std::string> &w);
        void changeMonster(int c, const std::vector<std::string> &w);
        // KICK <name> and OWNER <name>: owner only, while the lobby waits
        void kickMember(int c, const std::string &name);
        void handOver(int c, const std::string &name);
        // the lobby `c` owns and that has not started, or null after answering the ERROR
        Lobby *ownedWaitingLobby(int c, const char *notOwner);
        int memberNamed(const Lobby &l, const std::string &name) const;
        bool nameInMatch(const Lobby &l, const std::string &name, bool watchers) const;   // a live seat's (watchers: a watcher's)
        // HEALTH <own fps> <work ms> <hz> [sw] | HEALTH sw
        void setHealth(int c, const std::vector<std::string> &w);
        // joins lobby li (already validated): member, owner if first, JOINED, SETTINGS and MEMBERS
        void addMember(int c, int li, const std::string &name, const proto::Pick &pick);
        // `except`: a member left out of the costume check (the one changing monster)
        bool monsterFits(const Lobby &l, const proto::Pick &pick, std::string &err, int except = -1) const;
        void leaveLobby(int c);
        // a member's connection dropped: a ghost if it asked for rejoin (and the linger cap allows), else it leaves
        void dropMember(int c);
        // REJOIN <code> <token>: back into the lobby as the ghost the token names (single use; a new TOKEN follows)
        void rejoinLobby(int c, const std::vector<std::string> &w);
        // the ERROR line that keeps `name` out of lobby `l` (the owner's removals, a match on, a full lobby, another build), or "";
        // `seats`: the places taken (a JOIN counts the ghosts, whose players are coming back; their REJOIN counts only members)
        std::string admitError(Lobby &l, const Conn &c, const std::string &name, size_t seats, int monster = -1);
        // the ERROR line for a name or address the owner removed from lobby `l` (the ban still running), or ""
        std::string banError(Lobby &l, const Conn &c, const std::string &name);
        // drops expired ghosts: an owner's passes the lobby on; a lobby with nobody left closes
        void expireGhosts();
        int lingeringLobbies() const;   // open lobbies with ghosts and no member
        void capLingering(int lobby);
        static std::string newToken();
        bool closeIfEmpty(int lobby);
        void sendMembers(int lobby);
        // pings the members of waiting lobbies and tells each lobby its members' round trips (PINGS)
        void tickLobbyPings();
        // CHAT <text>: plain text to everyone in the member's waiting lobby, rate limited
        void chat(int c, const std::string &line);
        // VOICE on | off | to <name> <kind> <payload>: voice chat signaling between members of a lobby (wotm_net_voice.hpp), before and
        // during the match. The server relays the words and never looks inside a payload
        void voiceLine(int c, const std::vector<std::string> &w);
        // the member leaves voice (on its own, or with the lobby): the others in voice hear VOICE <code> off <name>
        void stopVoice(int c);
        // the member is in voice: it hears who else is, and they hear of it
        void grantVoice(int c);
        // whether the member may have another relay credential now (the caps per connection and per address), counting it if so
        bool takeVoiceMint(int c);
        std::map<std::string, std::vector<Clock::time_point>> voiceMints_;   // credentials minted within the last turnTtlS, by address key
        // SETTINGS <code> stage=<n or map id> wins=<n> mods=<list>
        std::string settingsLine(const Lobby &l) const;
        void sendSettings(int lobby);
        void startMatch(int lobby);
        // MATCH lobby=<code> players=<n> stage= wins= mods= monsters= names= seed= step= [bots=<seats>] you=<seat> token= port=
        // (`seat`: the receiver's own, or the one a watcher follows first; `token`: the receiver's)
        std::string matchLine(const Lobby &l, const Match &m, size_t seat, const std::string &token) const;
        // the global world (ServerConfig::world): opens its lobby, and each poll starts its countdown or match
        void openWorld();
        void resetWorld(Lobby &l);
        std::vector<std::string> worldList_;   // cfg_.worldStages, parsed in start()
        std::vector<std::string> bigMapList_;  // cfg_.bigMapStages, parsed in start()
        // The three questions a big-map check asks of a client in lobby `l` (each gathers the facts wotm::worldstages::bigMapPlay judges;
        // plays when the stage is no big map). Every caller asks exactly one (the table in PR #589):
        // - the NEXT fight on `stage`: none runs yet, a join restarts it, or the world picks its next city
        wotm::worldstages::BigMapPlay bigMapNextFight(const Conn &c, const Lobby &l, const std::string &stage, bool watcher) const;
        // - JOINING the running fight now: the seat it would take (`seat`), or watching it
        wotm::worldstages::BigMapPlay bigMapJoinFight(const Conn &c, const Lobby &l, bool watcher, int seat) const;
        // - the seat it HOLDS in fight `m` (the running one, or the one startMatch is making): `seat`, or -1 for its own (only in its lobby)
        wotm::worldstages::BigMapPlay bigMapHeldSeat(const Conn &c, const Lobby &l, const Match &m, int seat) const;
        // the ERROR line refusing client `c` big-map `stage` for `why`
        std::string bigMapRefusalFor(const Conn &c, const Lobby &l, const std::string &stage, wotm::worldstages::BigMapPlay why) const;
        void tickWorld();
        void tickWorldRotation();
        // the world's names and when each last did something (real input in a fight, a chat, vote or monster change; its first join
        // counts once): kept by name, since a page reloads (a new connection) at every rotation, and forgotten once out of the world for
        // kWorldNameForget. worldIdleMs takes out the ones idle that are not in a running fight
        struct WorldName
        {
            Clock::time_point activeAt{}, goneSince{};
        };
        std::map<std::string, WorldName> worldNames_;
        Clock::time_point worldPlayedAt_{};   // the last real input from a world seat: the copy VM is wanted copyIdleSleepMs after it
        void noteWorldActive(const std::string &name);
        void notePlay(const Match &m, const Slot &s, const std::vector<PadState> &states);
        void tickWorldIdle();
        void rotateWorld(int lobby);
        void restartWorldForJoin(int lobby, const std::string &joinerName);
        long long restartCooldownLeftMs(const Lobby &l, Clock::time_point now) const;
        void castVote(int conn, const std::vector<std::string> &w);
        bool voteOpen(const Lobby &l) const;
        // WORLD <code> waiting|fighting seats=<n>/<max> [start_in=<s>]: to the world's members at wire level 2
        void sendWorld(int lobby);
        // after its match, a world member whose fight is over gives its seat up (LEFT <code>)
        void leaveWorldMember(int lobby, const std::string &name, bool watcher = false);   // only a member of that role
        // mid-fight drop-in: seats 1 to 4 are the game's player seats, which stay with whoever has them for the whole fight; a bot of
        // seats 5 to 16 is taken by a late joiner. A parked fight's game has its own count of players (Match::gamePlayers)
        static constexpr size_t kFirstTakeableSeat = 4;
        static size_t firstTakeableSeat(const Match &m) { return m.parked ? static_cast<size_t>(m.gamePlayers) : kFirstTakeableSeat; }
        // a bot's seat a joiner who picked `monster` can take: the one with that species, else the lowest free one; -1 when none is free
        static int takeableSeat(const Match &m, int monster);
    public:
        // players in a lobby at most: past 8 only the world (--players up to 16 with --world-build: pad AIs past seat 8)
        static constexpr int kMaxLobbyPlayers = 8;
        // ServerConfig::copyRestart: the copies a world fight starts again at most after its first (one that keeps failing is not
        // started for ever)
        static constexpr int kCopyRestarts = 2;
        // the command line's rules on the server clock (wotm_server checks them): "" when they hold, else what is wrong
        static std::string clockArgsError(const ServerConfig &c)
        {
            if (c.privateClock && !c.serverClock)
                return "--private-clock needs --server-clock";
            // a world on the clock always has its copy; --private-clock asks for the clock in private matches, which have none
            if (c.serverClock && (c.world || !c.privateClock) && c.simExe.empty() && c.copySecret.empty())
                return c.world ? "--server-clock needs --sim-exe or --copy-secret-file (the server's copy of the world's fights)"
                               : "--server-clock needs --sim-exe or --copy-secret-file (the server's copy of the fight), or --private-clock";
            return "";
        }
        static int worldMonstersFor(int asked) { return std::clamp(asked, 8, 16); }
        // a count the flag gives as text, 0 or `low` to `high` (digits only); anything else -1, which Server::start refuses
        static int countFor(const std::string &text, int low, int high)
        {
            if (text.empty() || text.size() > 3 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
                return -1;
            const int n = std::atoi(text.c_str());
            return n == 0 || (n >= low && n <= high) ? n : -1;
        }
        // ServerConfig::worldBigMapMonsters for --world-bigmap-monsters: 0 (off) or 17 to 30
        static int worldBigMapMonstersFor(const std::string &text) { return countFor(text, 17, 30); }
        // ServerConfig::worldBigMapSeats for --world-bigmap-seats: 0 (off) or 17 to proto::kMaxSeats
        static int worldBigMapSeatsFor(const std::string &text) { return countFor(text, 17, proto::kMaxSeats); }
        // monsters in a past-16 fight with `seats` seats: the setting, at most what the past-16 tables hold with those seats (the game's
        // players, min(seats, 4), and 26 AIs: wotm_bigfight.hpp Past16Gate::kMaxPast16Ais) and never fewer than the seats
        static int bigMapFightMonsters(int seats, int asked) { return std::max(seats, std::min(asked, std::min(seats, 4) + 26)); }
        // monsters in a drop-in world fight with `seats` seats: the seats alone at the default 8; past 8 the setting, at most what the
        // game holds with those seats (wotm_monsters::maxInFight: 2 seats and 16 give 14) and never fewer than the seats
        static int worldFightMonsters(int seats, int worldMonsters)
        {
            return worldMonsters <= 8 ? seats : std::max(seats, std::min(worldMonsters, wotm_monsters::maxInFight(seats)));
        }
        // the stock species fewest monsters of the list play (the lowest on a tie); 0 when all ten are at wotm_monsters::kMaxOfOne
        static int leastUsedSpecies(const std::vector<std::string> &monsters);
    private:
        // the joiner (a member of the world's lobby) gets seat `seat` and the fight's MATCH line with join=1
        void reserveSeat(int ci, Lobby &l, int seat);
        // a joiner's seat goes back to its bot (the joiner never took it over, or it left)
        void releaseSeat(Match &m, Slot &s);
        // the member to save the room's state: a desktop before a phone, then the one trailing least, then the shortest round trip;
        // never a joiner, a bot, one away, one in `tried` or one in `skip`, nor one that missed snapshotTimeoutMs before; one past the clock's
        // limit only with `pastLimit` (the last resort: nobody else can send it). -1: nobody
        int pickDonor(const Match &m, const std::vector<int> &skip = {}, bool pastLimit = false) const;
        // whether seat `si` is a donor of the transfer under way whose share of the state has not all come yet
        bool sendingState(const Match &m, int si) const;
        // on the clock: whether seat `si`'s inputs trail the sealed frames by more than clockBehindMs (tickClock's measure)
        bool pastClockLimit(const Match &m, size_t si) const;
        // asks `donors` members for the state at a frame past the room's first incomplete one, for every joiner waiting: kTransferLead plus the
        // most any donor runs past that frame (its rollback budget) and the frames of its round trip (an ask lost on the way comes again
        // a round trip later), so that no donor has passed the frame when the ask reaches it;
        // with nobody to ask, those joiners are refused. When the states disagree, one more donor is asked (up to kMaxDonors), and the
        // joiners are refused when none is left
        static constexpr uint32_t kTransferLead = proto::kMaxWindow + 2u;
        static constexpr size_t kMaxDonors = 3;
        void beginTransfer(Match &m, size_t donors = 2);
        // every donor has sent its state: the one two sent alike goes to the joiners
        void settleTransfer(Match &m);
        void refuseWaitingJoiners(Match &m, const std::string &why);
        // a joiner that reached the fight: from the transfer's frame its inputs come in, and the state's parts as they arrive
        void attachJoiner(Match &m, Slot &s);
        void onSnapshotPart(Match &m, int si, const proto::SnapshotPart &part);
        // the state's parts not yet sent to each joiner; a donor that is gone or too slow is replaced
        void tickTransfer(Match &m);
        void keepOrDropState(Match &m);
        // READY from a joiner that has the state: its seat becomes its own at a frame far enough ahead that its first input arrives in
        // time (the bot's inputs fill up to it), and the joiner hears it (Takeover)
        // a joiner says it has run to `frame`: within kReadyLag of the room's first incomplete frame (the pace its inputs run at; a member
        // with rollback sends inputs past it by its window) it is seated (Takeover); further behind the room would wait for it, so it is
        // not yet (it says ready again)
        void onReady(Match &m, int si, uint32_t frame);
        // a stream-first joiner seated thin says its game holds the sealed frames (`frame`, from kReadyCheckedLag behind them to
        // kHashAheadMax past; once): its seat
        // runs the game from there, a joiner whose state is checked (checkJoiner) before its hashes join the quorum
        void onPromote(Match &m, int si, uint32_t frame);
        // a member being repaired says its game loaded the state it got (`frame`: that state's): its hashes from there are checked as a
        // joiner's (checkJoiner)
        void onRepaired(Match &m, int si, uint32_t frame);
        // seat `si` behind the clock: demoted to the stream if it can be (Slot::streamable, the copy up and drawing that seat), and
        // true; false: it is taken out as before
        bool demote(Match &m, size_t si, double behindS);
        static constexpr int kRedemoteMs = 30000;
        static constexpr uint32_t kReadyLag = 12;
        // and the server seats it only on what it checked itself: its newest hash that matched the room's is this close to that frame
        static constexpr uint32_t kReadyCheckedLag = 64;
        // a joiner's state hashes against the ones the room agreed on: one that differs refuses the joiner alone; kJoinerChecks equal
        // ones after its takeover make it a member like the others (its later hashes join the room's check)
        static constexpr int kJoinerChecks = 2;
        // a copy started mid-fight counts a check toward refereeing only for a frame this close to the room's newest agreed one: a copy
        // still catching up would hold the judging back
        static constexpr uint32_t kCopyCaughtUpFrames = 30;
        // a member's hash of a frame further than this past the frames sealed is dropped: no member runs that far ahead (its own input
        // of a frame can still be on its way when its hash is), and each such frame would hold an entry in the judging (kNoFrame too)
        static constexpr uint32_t kHashAheadMax = 3600;
        void checkJoiner(Match &m, int si);
        // a joiner not seated within dropInLimitMs, or left with no seated player to catch up with, is refused (the seat is the bot's); a
        // member being repaired that did not say it loaded the state by Slot::loadBy is taken out
        void tickJoiners(Match &m);
        // ---- spectators (docs/ONLINE.md "Watching a fight") ----
        // WATCH <code> <name> [password]: a member with the watcher role; a fight in progress sends its MATCH line with watch=1 (and
        // join=1: the room's state comes first), a waiting lobby sends it when the match starts
        void watchLobby(int ci, const std::vector<std::string> &w);
        // the fighters of a lobby: its members that are not watchers, in order
        std::vector<int> fighters(const Lobby &l) const;
        int watcherCount(const Lobby &l) const;   // the lobby's watchers plus the ones still watching its match, by name
        // the member's watcher entry in the lobby's match (a token and the MATCH line); `midFight`: the room's state comes first
        void addWatcher(Lobby &l, Match &m, Conn &c, bool midFight);
        // a watcher that reached a started fight: Start, the seats' drops, then the room's state (the shared Transfer, or its cache)
        void attachWatcher(Match &m, Slot &s);
        // with --spectate-delay a watcher may only get a kept state at least that old (a donor's state is the live fight)
        bool stateOldEnough(const Match &m) const;
        std::chrono::milliseconds stateCacheLife() const;   // stateCacheMs, cut to half the watcher lag limit
        // the slots and watchers still waiting for the room's state (Transfer), joiners first
        std::vector<Slot *> stateWaiters(Match &m);
        // a member waiting out a fight on the city's big version, which its game can't play (joinLobby): no seat in that fight
        bool waitsBigMapFight(const Lobby &l, const Conn &c) const;
        int bigMapWaiters(const Lobby &l) const;   // how many members of `l` do
        static bool holdsPlace(const Slot &s);     // a live seat, or one reserved for a joiner: it holds one of the world's places
        bool carriesTransfer(const Match &m, size_t slot) const;   // its connection carries the room's state now (either way)
        bool servesAtFight(const Match &m, const Slot &s) const;
        void askStateAtFight(Match &m);
        // a watcher more than watchBehindMs of frames behind the newest input (its acks) is dropped; the cache expires
        void tickWatchers(Match &m);
        // out of the match (Reject with `why` when its connection is up, or Desync when `desyncFrame` is given) and, in the world, out of
        // the lobby too
        void dropWatcher(Match &m, size_t wi, const std::string &why, uint32_t desyncFrame = kNoFrame);
        void sendStartAndDrops(Match &m, const Slot &s);
        // every watcher out: the match ended, was cancelled or rotates
        void dropWatchers(Match &m, const std::string &why);
        // the thin spectators out: the copy that drew for them left, or the one started again did not come back in time
        void dropThinSpectators(Match &m, const std::string &why);
        // the first frame of player q's inputs not to send to a watcher: what has arrived, less the spectate delay (none for the server's
        // copy, which runs with the room)
        uint32_t watcherRelayEnd(const Match &m, const Slot &w, size_t q) const;
        uint32_t watcherNeed(const Match &m, const Slot &w) const;
        // a watcher's state hash against the frames the room agreed on: one that differs is told (Desync) and dropped, the room untouched
        void checkWatcher(Match &m, size_t wi);
        // peer->data of a watcher: slot index kWatcherTag + its index (Match::watchers), apart from the seats' 0 to kMaxSeats
        static constexpr int kWatcherTag = 32;
        static_assert(kWatcherTag >= proto::kMaxSeats, "a seat's tag stays below the watchers'");
        // the Slot a match connection belongs to (a seat or a watcher), or null
        Slot *receiverOf(Match &m, int slot);
        // ---- the server's own copy of a world fight (docs/investigacoes/2026-12-05/server-sim) ----
        // a world fight's match was made: a watcher entry the server trusts (Slot::referee) and the headless game started for it, with
        // the environment a member's MATCH line gives its game; with nothing to start (or a start that fails) the fight is as without it.
        // `midFight`: the fight runs already (its host connected late, or the copy started again), so the copy takes a member's state
        // first (Slot::lateCopy). False: it did not start
        bool startCopy(Lobby &l, Match &m, bool midFight = false);
        // the copy started mid-fight holds the room's state: it referees from now on, with the hashes it sent for frames not judged yet
        void makeReferee(Match &m, size_t wi);
        // whether seat `si` is the only member whose hashes are judged (checkHashes) right now
        bool onlyVoter(const Match &m, int si) const;
        // the environment of the copy's game (the MATCH line's fields as tools/net_lobby.py match_env sets them, and its role)
        std::vector<std::string> copyEnvironment(const Lobby &l, const Match &m, const Slot &copy) const;
        // the copy while it referees: started and not out of the fight (until its game reaches the match the judging waits for it, which
        // ServerConfig::copyBehindMs bounds); it donates once its connection is there. Null otherwise
        Slot *refereeOf(Match &m);
        const Slot *refereeOf(const Match &m) const;
        // a spectator from this connection only draws (ServerConfig::thinStream): it asked, its build knows it, and the fight has its
        // copy live, no spectate delay and room for one more
        bool thinFor(const Lobby &l, const Match &m, const Conn &c) const;
        // a member from this connection is a thin player (docs/ONLINE.md "Thin players"): it runs no game and holds its seat by its samples
        // alone, so it sends no hashes and takes no state. It asked to only draw (or, on a big-map stage, `bigMap`, to join on the stream
        // first: its own game could not keep a big map's pace, so it stays on the stream), its build knows thin players, and the fight runs on the
        // server clock with the copy drawing (live, for a fight in progress: `midFight`) and no spectate delay, in a seat the copy draws
        // (proto::kSceneSeats)
        bool thinPlayerFor(const Match &m, const Conn &c, size_t seat, bool midFight, bool bigMap) const;
        bool bigMapFight(const Lobby &l) const;   // the lobby's stage is one of --bigmap-stages
        bool copyCanStart() const;   // a copy of a fight can start now: in a process here (--sim-exe, or a test's simStart) or on a connected copy host
        // the fight's thin players without the copy's drawing (it left, or never started): taken out, a reserved one too
        // keepGames: the seats whose game runs (a stream-first joiner's, a demoted member's: Slot::promote) stay
        void dropThinPlayers(Match &m, const std::string &why, bool keepGames = false);
        // the server's copy is out, the referee or one started mid-fight that has not refereed yet (Slot::lateCopy)
        void dropCopy(Match &m, const std::string &why);
        // ServerConfig::copyRestart: the copy started again cannot draw (it failed to start); its thin seats go as with no restart
        void copyNotComingBack(Match &m);
        void refereeLate(Match &m, uint32_t frame);   // ServerConfig::copyStallKeepsSeats: the copy's hash is late
        // the thin spectators' and thin players' frames of the copy's drawing, a part at a time as each one's connection takes them
        void sendScenes(Match &m);
        void sendScene(Match &m, Slot &w);
        // the copy is out of the fight (`why` to it, `desyncFrame` for a state that differs): the fight goes on as without it
        void dropReferee(Match &m, const std::string &why, uint32_t desyncFrame = kNoFrame);
        // its kills and deaths (Score): kept for the summary, a diagnostics line when they change
        void onScore(Match &m, const proto::Score &s);
        // the kills and deaths of seat `slot` over the frames from `from` up to `end` (excluded; kNoFrame: up to the newest report), as the
        // copy counted them; false when it reported none
        static bool scoreOf(const Match &m, size_t slot, uint32_t from, uint32_t end, int &kills, int &deaths);
        // a transfer's donor is a seat (its index) or the copy (kRefereeDonor)
        static constexpr int kRefereeDonor = -2;
        Slot *donorSlot(Match &m, int donor);
        // a match that ends, or a copy out of the fight, takes the copy's process along: asked to end (SIGTERM) after `askAfterMs` (a copy
        // told its state differs ends by itself, writing what it keeps for a desync first) and reaped by tickCopies, killed if it is
        // still there kCopyGraceMs later; the server never waits on it
        static constexpr int kCopyGraceMs = 2000;
        // the server clock: how far ahead of the sealed frames a member may propose, and the most frames one poll seals (a server that
        // stalled seals what is overdue over a few polls)
        static constexpr int kClockLeadMs = 2000, kClockSealsPerTick = 64;
        static constexpr int kCopyToldMs = 5000;   // what a copy told its state differs gets to end by itself
        struct RetiringCopy
        {
            std::unique_ptr<Process> process;
            Clock::time_point askAt, killAt;
            bool asked = false;
            std::string lobby;   // its lobby's code, for the log
            bool killed = false;            // sent its one SIGKILL (a remote one: COPY KILL); given up at giveUpAt if still there
            Clock::time_point giveUpAt{};
        };
        std::vector<RetiringCopy> retiring_;
        void retireCopy(Match &m, int askAfterMs = 0);
        void tickCopies();
        // the copy host (ServerConfig::copySecret, wotm_copy_host.hpp): its connection (-1: none), the copies it runs by id (their state
        // follows its COPY lines; all end with copyhost::kHostGone when it goes) and the next id
        int copyHost_ = -1;
        std::map<std::string, std::shared_ptr<RemoteCopy::State>> remoteCopies_;
        uint64_t nextCopyId_ = 1;
        // COPYHOST and COPYPROOF from a connection that is no member, and the lines of the proven host
        void copyHostHello(int c, const std::vector<std::string> &w);
        void copyHostLine(int c, std::string line);
        // sealed with the host's session; false (and the host is gone) when its connection failed
        bool sendToCopyHost(const std::string &line);
        void tickCopyHost();   // the copy port's unproven connections' time, the host's pings and silence
        void copyHostGone();
        // starts the copy on the host; false with `err` when none is connected or the environment can't go in a line
        bool startRemoteCopy(const Lobby &l, Match &m, const std::vector<std::string> &env, std::string &err);
        // on-demand copy VM waker (ServerConfig::copyWake)
        std::unique_ptr<ChildProcess> copyWakeProc_;
        std::string copyWakeAction_;              // "start", "stop", or "enforce" while copyWakeProc_ runs
        Clock::time_point copyWakeStartedAt_{};   // when copyWakeProc_ launched (for copyWakeTimeoutMs)
        bool copyWakeTerminated_ = false;         // non-blocking timeout kill: SIGTERM sent
        bool copyWakeKilled_ = false;             // non-blocking timeout kill: SIGKILL sent
        Clock::time_point copyWakeKillAt_{};      // when to escalate SIGTERM to SIGKILL
        Clock::time_point copyWakeLastAt_{};      // last time "start" ran (or budget was exhausted)
        bool copyWakeEver_ = false;
        bool copyBudgetExhausted_ = false;        // true after budget-exhausted: backs off start retries to copyBudgetBackoffMs
        Clock::time_point copyBudgetCheckedAt_{}; // last time "enforce" ran (or copy host connected)
        bool copyMayBeRunning_ = false;           // true after server start, copy host connect, or start ok; cleared after stop ok
        bool copyIdleArmed_ = false;
        Clock::time_point copyIdleSince_{};
        std::string copyBudgetAlertMonth_;        // the month the budget alerts below are for ("YYYY-MM", from enforce's output)
        int copyBudgetAlerted_ = 0;               // the highest alert raised in it: 0, 50 or 80 (percent of the monthly hours)
        bool copyWanted(Clock::time_point now) const;
        void launchCopyWake(const std::string &action);
        void checkCopyBudget(const std::string &out);
        void tickCopyWake();
        void copyWakeDiag(const std::string &text);
        // DIAG <key=value>...: a page's report, journaled and filed under its player and lobby (never answered, never relayed)
        void diagReport(int c, const std::string &line);
        // a line of the server's own diagnostics, "src=server lobby=<code> <text>", to the journal and to the lobby's file
        void diagEvent(const Lobby &l, const std::string &text);
        void diagLine(const std::string &file, const std::string &line, bool fromServer = true);
        // the server's view of every player of a started match: transport, Hz, delay, round trip, how input packets arrived
        void diagTick(Match &m, const Lobby &l);
        void sampleBehind(Match &m);
        void holdbackTick(Match &m, const Lobby &l);
        // who holds the match back and why changed: a HOLD line to the lobby's members at wire level 3 (a note for the page, nothing else)
        void sendHold(const Lobby &l, const PaceWatch::Note &note);
        // nobody holds the match back any more (a member left, the match stopped or ended): the pages hear it if they were told someone did
        void clearHold(Match &m);
        // the first frame a member's inputs lack, counted as if its delay were not cut by the rollback (a cut of c frames sends inputs for
        // frames c lower, which is not trailing)
        static uint32_t reach(const Match &m, size_t slot);
        std::string newCode();
        int lobbyByCode(const std::string &code) const;
        int openLobbies() const;
        std::string lobbyLine(int i) const;
        // the places a lobby holds: the world's, or a world fight's seats when it seats past them (--world-bigmap-seats)
        int seatsOf(const Lobby &l) const
        {
            if (!l.world)
                return std::min(cfg_.maxPlayers, kMaxLobbyPlayers);
            return l.match ? std::max(cfg_.maxPlayers, static_cast<int>(l.match->slots.size())) : cfg_.maxPlayers;
        }

        void updateCounts();
        // the day's visitor count: a browser's lobby connection is counted, and the journal gets the count every hour and when the UTC day ends
        void countVisitor(const std::string &address, const std::string &country);
        void logVisitors();
        void announceLoop();

        void serviceEnet(int ms);
        // WebSocket: accepts, answers handshakes, and hands each connection to the lobby (/lobby) or the match (/match)
        void serviceWebSockets();
        void retireWs(std::unique_ptr<WsLink> link, Clock::time_point now);
        // a refused plain-TCP connection: its last line goes out, its writing half is shut, and it drains until EOF or wsCloseGraceMs
        void retireTcp(LineSocket &&s, Clock::time_point now);
        void drainClosingTcp();   // each poll: reads and drops what the retired connections send, closes them at EOF or their deadline
        void onReceive(PeerRef peer, const std::vector<uint8_t> &data);
        void onDisconnect(PeerRef peer);
        void refuse(PeerRef peer, const std::string &why);   // sends Reject{why} and closes the connection
        // seat `si`'s game went to the background or is back: kept for the seat, and every other member is told (proto::Away)
        void setAway(Match &m, int si, bool away);
        void onJoin(PeerRef peer, const proto::Join &j);
        // out of the match as if it left; `recheck` false leaves the state hash check to the caller (several members taken out at once)
        void dropSlot(Match &m, int slot, bool recheck = true);
        // ends the lobby's match if every slot has left, returning true when the match closed
        void writeSummaries(const Match &m, const Lobby &l);
        // one seat's: a seat nobody reached, a joiner never seated, or one that went before the first frame played nothing. `endFrame`:
        // the first frame its holder no longer had it (kNoFrame: the seat's drop frame, or the match's end)
        void writeSummary(const Match &m, const Lobby &l, size_t slot, uint32_t endFrame = kNoFrame);
        bool finishMatchIfEveryoneGone(int lobby);
        void tickMatches();
        // the bot seats' inputs (bot-marked), up to the newest frame any member has sent: nobody ever waits for a bot
        void fillBots(Match &m);
        // ---- the server clock (docs/investigacoes/2026-12-06/server-clock) ----
        // a frame's deadline, the moment it is sealed
        Clock::time_point clockDeadline(const Match &m, uint32_t frame) const;
        // the frames start once every member's game ran its first fight frame (its first two proposals came; or
        // ServerConfig::clockStartWaitMs after the start, without the late ones); then every frame past its deadline is sealed, a
        // member whose proposals trail the sealed frames by clockBehindMs is taken out (counted from its own first frame), and one
        // whose game never ran its first frame is taken out clockStartTimeoutMs after the start. A world fight with one human waits for
        // it instead (ServerConfig::loneLoadMs)
        void tickClock(Match &m, Lobby &l);
        // the seat of a world fight's one human, while no other human is seated in it, nobody watches it (the server's copy is nobody)
        // and no member waits it out for the next fight (a 64 MB game during a big-map fight: a world standing still holds it
        // back): -1 otherwise, and for a seat on the copy's stream (a thin player runs no game to wait for)
        int loneSeat(const Match &m, const Lobby &l) const;
        // whether a match still waiting for its games lets go of the ones not connected yet (ServerConfig::joinTimeoutMs, loneLoadMs)
        bool joinTimedOut(Match &m, const Lobby &l, Clock::time_point now);
        // whether the page of a world match's only human (in `seat`) died while it loads: its lobby link, pinged each second, answered
        // nothing for lobbySilenceMs since the later of its last pong and this wait's start (Match::loneWaitSince); nullopt for a link
        // without pings (a native game's TCP line says nothing of its life)
        std::optional<bool> lonePageSilent(Match &m, const Lobby &l, int seat, Clock::time_point now);
        // the lobby connection of the member in `seat` (by name, not a watcher's); null once it closed
        const Conn *lobbyConn(const Match &m, const Lobby &l, int seat) const;
        // Match::loneWait, each poll, for the one question every lone rule asks (joinTimedOut, tickClock, the vote and the rotation):
        // is the world's only human, still loading, waited for? Before the start, while its game is not connected and nobody else is
        // in the world, if its lobby link answers pings (a link without pings keeps joinTimeoutMs: no wait); after it, while its
        // first fight frame has not run (loneSeat), on the clock. Waited for while its page lives (lonePageSilent; after the start a
        // link without pings has its match connection as its sign of life) up to loneLoadMs from
        // that wait's start (Match::loneWaitSince, which it sets)
        void updateLoneWait(Match &m, const Lobby &l, Clock::time_point now);
        // the seat of a match's only human seat while that seat's game has not connected yet (Slot::joined); -1 otherwise
        int unconnectedLoneSeat(const Match &m) const;
        // the humans in a world besides `name`: its other fighters (one waiting out a big-map fight included) and its watchers
        size_t humansBesides(const Lobby &l, const std::string &name) const;
        int humanSeats(const Match &m) const;   // the seats a connected human holds (a joiner's reserved one included)
        void sealFrame(Match &m);
        // a member's proposals (Input.own): kept for their frame's seal, each one's slack measured
        void onProposals(Match &m, int si, const proto::InputRun &own);
        // #124: a private match on the clock at 60 Hz whose members and watchers all know the switch (proto::kWireStepSwitch), not
        // switched yet
        bool canSwitchStep(const Match &m) const;
        // #124: seat `si`'s game cannot hold 60 Hz (clock::RateWatch): the match runs at 30 Hz from a frame far enough ahead that no
        // member has run it (its delay and rollback window, and kStepLeadMs more), told to every member and watcher (proto::Step)
        void switchToHalfRate(Match &m, size_t si);
        static constexpr int kStepLeadMs = 500;
        // #124: the first frame of inputs not to send to `s` while it has not said StepSeen: it could run the switch frame with none
        // (a rollback window lets a member run that many frames past its inputs: the most one can be, proto::kMaxClockWindow, since a
        // window it declared may grow before the server hears of it)
        static uint32_t stepHold(const Match &m, const Slot &s)
        {
            const uint32_t f = m.clock.stepFrom, ahead = 1u + (s.watcher ? 0u : proto::kMaxClockWindow);
            return f == kNoFrame || s.stepSeen ? kNoFrame : f > ahead ? f - ahead : 0u;
        }
        // what a member is told it may stop resending (Inputs.ackOwn): its proposals received, or in lockstep its inputs received
        static uint32_t ownAck(const Match &m, size_t slot);
        // the wire level a client needs to join or watch a fight past 16 monsters: kWirePast16, and kWireSeatsPast16 once it seats past 16
        static int past16Wire(const Match &m)
        {
            return m.slots.size() > static_cast<size_t>(proto::kMaxPlayers) ? proto::kWireSeatsPast16 : proto::kWirePast16;
        }
        void sendInputs(Match &m, int slot);
        // the first frame of player q's inputs not to send to `slot`: what has arrived, and of its own seat only what came before its
        // own inputs (a joiner's seat before its takeover: the bot's)
        static uint32_t relayEnd(const Match &m, size_t slot, size_t q)
        {
            const uint32_t have = m.inputs.nextMissing(static_cast<int>(q));
            const uint32_t end = q != slot || m.clock.on ? have : std::min(have, m.slots[slot].ownFrom);   // on the clock its own seat comes back sealed
            return std::min(end, stepHold(m, m.slots[slot]));
        }
        void checkHashes(Match &m);
        // a member whose state differs from the majority's on `frame` (quorum): told so, then out of the match as if they left
        void takeOutOnDesync(Match &m, int slot, uint32_t frame, const std::string &blocks);
        // that member repaired instead, when it can be (Slot::repairable, the copy up, no repair within kRepairMs, not being repaired): told so (Repair),
        // given the copy's state as a joiner, and checked as one (checkJoiner) until its hashes match the room's again; false: taken out
        bool repair(Match &m, int slot, uint32_t frame, const std::string &blocks);
        static constexpr int kRepairMs = 60000;
        static constexpr unsigned kMaxPromoteStateRetries = 10u;   // matches DemoteRetryWatch::kMaxRetries
        static constexpr uint32_t kRepairMaxTransferAge = 180u;   // active transfer older than this (well below client's 256-frame discard window) is not shared by a repair
        void send(PeerRef peer, uint8_t channel, const std::vector<uint8_t> &data, bool reliable);
        // whether the peer's connection took everything sent to it so far: a WebSocket has nothing queued, an ENet peer no reliable data
        // waiting for its window (the state's parts go to a joiner only as fast as its connection takes them)
        bool caughtUp(PeerRef peer) const;
        Match *matchOf(PeerRef peer, int &slot);
        static void *&dataOf(PeerRef peer);
        // a round trip at its high end: ENet's smoothed one plus twice its variation (a WebSocket's is a single ping)
        uint32_t rttHighOf(PeerRef peer) const;
        uint32_t rttOf(PeerRef peer) const;   // the plain round trip (what a player is told: proto::Rtt)
        uint32_t testRttOf(PeerRef peer) const;   // what setTestRtt adds to this peer's round trip
        // each player's round trip as the delay sees it for a rise, or with `fall` for a fall (0 for one that left or is not seated yet)
        std::vector<uint32_t> rttLevels(Match &m, bool fall = false);
        void pace(Match &m, const Lobby &l);

        ServerConfig cfg_;
        Listener listener_, wsListener_, copyListener_;
        std::vector<Clock::time_point> copyProofFails_;   // wrong proofs on the copy port within copyProofWindowMs
        std::vector<std::unique_ptr<Conn>> conns_;
        std::vector<std::unique_ptr<WsLink>> wsPending_;   // accepted, handshake not done yet
        std::vector<std::unique_ptr<WsPeer>> wsPeers_;     // browsers on /match
        std::vector<ClosingWs> wsClosing_;                 // refused/closing WebSockets draining until EOF or deadline
        std::vector<ClosingTcp> tcpClosing_;               // refused plain-TCP connections draining the same way
        std::vector<Lobby> lobbies_;
        diag::Archive archive_;
        Clock::time_point lastPrune_{};
        diag::PassTimer pass_;   // times each loop pass for the line that names a slow one
        VisitorCounter visitors_{[] {
            static std::random_device rd;   // made when the server is, so a failure shows at start and not at midnight
            return (static_cast<uint64_t>(rd()) << 32) | rd();
        }};
        Clock::time_point lastVisitorLog_ = Clock::now();
        _ENetHost *host_ = nullptr;
        bool enetUp_ = false;
        std::mt19937_64 rng_;
        // what the announcer sends the master (updated by poll): open lobbies, lobbies waiting for players, players in all lobbies
        std::atomic<int> open_{0}, waiting_{0}, players_{0};
        std::atomic<uint32_t> testRttMs_{0};
        std::atomic<int> testRttSeat_{-1};
        std::thread announcer_;
        std::mutex announceMu_;
        std::condition_variable announceCv_;
        bool stopAnnouncing_ = false;
    };
}
