// ABOUTME: Network match client (on its own thread, over ENet or WebSocket): joins with the lobby token, sends local inputs, receives
// ABOUTME: the others' and hands the game the lockstep timeline. No game code; wotm.exe uses it through wotm_sync.inc.
#pragma once

#include "wotm_lockstep.hpp"
#include "wotm_net_proto.hpp"
#include "wotm_net_scenezip.hpp"
#include "wotm_net_statezip.hpp"
#include "wotm_net_transport.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace wotm_net
{
    struct ClientConfig
    {
        std::string host;   // a host name or address (ENet, with port), or a ws:// or wss:// URL (WebSocket: the browser version)
        uint16_t port = proto::kDefaultPort;
        std::string token, buildId, configHash, name;
        std::vector<bool> bots;     // the seats the AI holds from the start (MATCH bots=, proto::seatList): their first frames are bot inputs
        bool lateJoin = false;      // MATCH join=1: this PC takes a bot's seat in a running fight (snapshot, catch-up, takeover)
        bool thin = false;          // MATCH thin=1: this PC runs no game (it never waits for a frame, so its samples drop the old inputs)
        // MATCH watch=1: a spectator. It takes Welcome with proto::kWatcherSlot (no seat; any seat is refused), gets every seat's inputs
        // and sends acks and hashes only: pushSample and pushLocal do nothing, ready() is never sent. With lateJoin it gets the room's
        // state first, as a joiner does
        bool watch = false;
        int dropInputPercent = 0;   // test: discards this percentage of the input packets sent
        int sendDelayMs = 0;        // test: holds each input packet back this long before sending it (a far member's uplink)
        bool stallOnRepair = false; // test: once told Repair, it reads its connection no more (a client that never takes the state in)
        // MATCH clock=1: the server clock (docs/investigacoes/2026-12-06/server-clock). This player's own inputs are proposals sent to
        // the server, and its own seat's inputs in the timeline are the ones the server sealed, as every other seat's
        bool clock = false;
        int wire = proto::kWire;   // this build's wire level, said on the match connection (WireLevel) from kWireWideSeats; test: lower
        bool sayStepSeen = true;   // answers a Step with StepSeen (#124); test: false, a client that never does
    };

    class MatchClient
    {
    public:
        enum class Status
        {
            Idle,
            Connecting,   // looking for the server
            Waiting,      // in the match, waiting for the others to arrive
            Running,
            Rejected,     // the server rejected us (message() says why)
            Desynced,     // the states diverged; the match stopped
            Lost          // connection dropped
        };

        MatchClient() = default;
        ~MatchClient();
        MatchClient(const MatchClient &) = delete;
        MatchClient &operator=(const MatchClient &) = delete;

        bool start(const ClientConfig &c, std::string &err);
        void stop();

        Status status() const;
        std::string message() const;
        // true once the match has started (everyone arrived); false on timeout or if rejected
        bool waitStarted(int ms);
        int localPlayer() const;   // -1 for a spectator
        bool watching() const;     // a spectator the server welcomed without a seat
        int players() const;
        // the newest frame any seat's inputs reach: a spectator's lag is this less the frame it has run (the overlay's "n frames behind")
        uint32_t newestFrame() const;
        uint32_t delay() const;   // this player's current input delay (it follows the server's Pace advice one frame at a time)
        uint32_t delayTarget() const;   // the delay the server advised last (Pace), which delay() moves to
        uint32_t acked() const;   // the first of this player's own frames the server says it lacks (what it resends from)
        std::vector<std::string> names() const;
        uint32_t rttMs() const { return rtt_.load(); }

        // local input that applies on frame `frame` (sampled `delay` frames earlier)
        void pushLocal(uint32_t frame, const PadState &s);
        // the local sample taken at the start of a frame: it fills the frame(s) the delay schedule gives it (LocalSchedule). Returns
        // the frame that carries this sample (kNoFrame: not in a running match, or the schedule skipped it). `fills`, when given: every
        // frame it filled and with what, in order (a delay rise puts a repeat of the sample before first; a fall's skipped sample fills
        // none and its mouse goes with the next one's)
        static constexpr uint32_t kNoFrame = 0xFFFFFFFFu;
        uint32_t pushSample(const PadState &s, std::vector<std::pair<uint32_t, PadState>> *fills = nullptr);
        // a client that runs no game (a thin player, docs/ONLINE.md "Thin players"): its next sample is due when the frame it fills is
        // within its delay of the frames sealed, as for a game that runs each frame once it is sealed. Seals seen late (a busy page)
        // then make a few samples due at once, whose frames are sealed already (the seal merges them), instead of every later sample
        // going that far ahead. False before a joiner's takeover
        bool sampleDue() const;
        // waits up to `ms` for everyone's inputs for the frame; false if some are missing, or if the match stopped
        bool waitFrame(uint32_t frame, int ms);
        PadState input(int player, uint32_t frame) const;
        // rollback: true with the player's input for the frame when it has arrived; the input to predict for a frame that hasn't
        // (the newest that arrived from that player); the first frame some player's input is missing for
        bool arrived(int player, uint32_t frame, PadState &s) const;
        PadState prediction(int player) const;
        // the input to predict for `player` on `frame`: on the server clock (ClientConfig::clock) this player's own seat is predicted by
        // what it proposed for that frame (the input it sampled); any other seat, and every seat in lockstep, as prediction(player)
        PadState prediction(int player, uint32_t frame) const;
        uint32_t firstMissing() const;
        // rollback: this PC's budget (proto::Window), sent to the server when it changes; the server cuts the others' delays by it
        void setBudget(uint32_t frames);
        // players with no input for the frame (for the "Waiting for ..." message)
        std::vector<int> missing(uint32_t frame) const;
        // state hash of the frame, with the 256 block hashes it came from (optional: the server then names the differing blocks)
        void sendHash(uint32_t frame, uint64_t hash, std::vector<uint64_t> blocks = {});
        // every seat's kills and deaths at the frame (proto::Score): the server hears it only from its own copy of the fight
        void sendScore(uint32_t frame, const std::vector<uint16_t> &kills, const std::vector<uint16_t> &deaths);
        // Thin spectators (docs/investigacoes/2026-12-06/thin-client). The server's copy: the drawing of a frame for one seat's view, sent
        // in parts (a newer one of that seat replaces one not sent yet), and the seats thin spectators follow (proto::SceneSeats: bit n
        // for seat n). A thin spectator (MATCH thin=1): the seat it follows, and true with the newest whole frame of the copy's drawing
        // (and the seat it is drawn for), once; false when none newer came
        void sendScene(uint32_t frame, const std::vector<uint8_t> &bytes, uint8_t seat = 0);
        uint32_t sceneSeats() const;
        void sendSceneSeat(uint8_t seat);
        bool takeScene(uint32_t &frame, std::vector<uint8_t> &bytes, uint8_t *seat = nullptr);
        // what came so far: frames of drawing opened, the bytes they took on the wire (packed), and whole frames that did not open (one
        // packed against a frame this spectator does not have: the picture waits for the next frame sent alone)
        struct SceneStats
        {
            uint64_t frames = 0, wireBytes = 0, refused = 0;
        };
        SceneStats sceneStats() const;
        // waits for the server to acknowledge every local input already sent
        bool waitAcked(int ms);
        uint32_t dropFrame(int player) const;   // 0xFFFFFFFF if not dropped
        uint32_t desyncFrame() const;           // 0xFFFFFFFF if none
        // this player's game went to the background (a hidden browser tab) or came back: the others' "Waiting for" message says so
        void setAway(bool away);
        bool away(int player) const;
        // "Waiting for <names>" for the players with no input for the frame, noting the ones whose game is in the background
        std::string waitingText(uint32_t frame) const;

        // Mid-fight drop-in (proto::SnapshotAsk and the rest). A member the server picked as the donor: the frame its state is wanted
        // at or after (kNoFrame: none), and the state saved at `frame` (at or after the one asked), sent in parts
        uint32_t snapshotAsked() const;
        void sendSnapshot(uint32_t frame, const std::vector<uint8_t> &state);
        // A late joiner (ClientConfig::lateJoin): true once the whole state has arrived, with the frame it was saved at. The timeline
        // keeps the fight's first frames (the joiner runs them to build the baseline the state is decoded against) until the game says
        // it restored the state (restored()); it then starts at that frame (InputTimeline::startAt). ready() tells the server it has run
        // up to about the room's frame; takeoverFrame() is the frame its seat becomes its own (kNoFrame until the server says), and
        // from it on pushSample fills its seat
        bool snapshot(std::vector<uint8_t> &state, uint32_t &frame) const;
        // total snapshot bytes received across transfers, as they came over the line (packed: statezip) (monotonic: lets callers detect
        // download progress vs stall)
        uint64_t snapshotBytesReceived() const;
        // why the last state was refused when it came (packed: statezip; snapshot() then gives it empty), or empty
        std::string snapshotRefusal() const;
        void restored(uint32_t frame);
        void ready(uint32_t frame);
        uint32_t takeoverFrame() const;
        // A stream-first joiner (MATCH promote=1, proto::kWireStreamFirst), seated at once as a thin player while its game takes the
        // state and catches up hidden: its game holds the sealed frames, so from `frame` its seat is a member that runs the game (its
        // hashes are checked from there)
        void promote(uint32_t frame);
        // Demoted member retrying promotion after a pause on the stream: asks the server for a fresh copy state (Promote{kNoFrame}).
        void requestPromoteState();
        // Switches thin input discarding on/off after start (a stream-first joiner keeps inputs for catch-up, then turns discarding on
        // if its device falls back to staying on the stream)
        void setThin(bool thin);
        // the frame the server last moved this member's seat to the stream from (proto::Demote: its game fell behind the clock), kNoFrame
        // if never: it samples on a thin player's schedule (sampleDue) and draws the copy's stream of its seat until it promotes again
        uint32_t demotedAt() const;
        // true when its last demotion is for the rest of the fight (demoted again within 30 s): the server takes no Promote
        bool demotedForGood() const;
        // #124: the frame the match switches its step from (proto::Step: every frame from it is `step` fields), kNoFrame if it never did
        uint32_t stepFrom(uint8_t &step) const;
        // A member whose HELLO said repair=1: the frame its state last differed from the copy's on (proto::Repair), kNoFrame if never.
        // The copy's state then arrives as a joiner's (snapshot()), for its game to load and run on from
        uint32_t repairAt() const;
        // its game loaded that state, of `frame` (snapshot()), and runs on from it: the server checks its hashes from there
        void repaired(uint32_t frame);
        // Clears pending repair / promote-state input retention when cancelled (e.g. demotion or stayThin).
        void cancelRepair();
        // True when every player's sealed inputs from `frame` onward are still in the timeline (not discarded by waitFrame).
        bool inputsKeptFrom(uint32_t frame) const;

    private:
        using Clock = std::chrono::steady_clock;
        void run();
        void handle(const std::vector<uint8_t> &data);
        void sendInput(Clock::time_point now);
        void setStatus(Status s, const std::string &msg);

        mutable std::mutex mu_;
        std::condition_variable cv_;
        std::thread thread_;
        std::atomic<bool> stop_{false};
        std::atomic<uint32_t> rtt_{0};
        // the round trip the server measures (proto::Rtt): once it has sent one, the ping reported is the server's, since a browser's
        // transport can't time the pings itself
        std::atomic<uint32_t> serverRtt_{0};
        std::atomic<bool> haveServerRtt_{false};
        std::unique_ptr<Transport> net_;
        bool connected_ = false;
        ClientConfig cfg_;
        std::mt19937 rng_{12345u};

        // guarded by mu_
        Status status_ = Status::Idle;
        std::string message_;
        int local_ = -1, players_ = 0;
        bool watching_ = false;   // Welcome gave kWatcherSlot (ClientConfig::watch)
        LocalSchedule schedule_;
        std::vector<std::string> names_;
        InputTimeline inputs_{0, 0};
        std::vector<std::pair<int, uint32_t>> drops_;   // drops (including ones that arrive before the start)
        uint32_t serverAck_ = 0;                        // first local frame the server doesn't have yet
        std::vector<uint32_t> sentAcks_;
        std::vector<proto::Hash> hashQueue_;
        // on the server clock: this player's proposals by frame (sent from serverAck_ on, kept until sealed), and the first not made yet
        std::map<uint32_t, PadState> proposed_;
        uint32_t proposedNext_ = 0;
        std::deque<std::pair<Clock::time_point, std::vector<uint8_t>>> held_;   // ClientConfig::sendDelayMs: input packets held back
        std::vector<proto::Away> awayQueue_;
        std::vector<proto::Window> windowQueue_;
        std::vector<std::vector<uint8_t>> controlQueue_;   // encoded control messages from the game's thread (snapshot parts, ready)
        // by seat, the newest frame of the copy's drawing not sent yet, in parts (sent once the frames before have left:
        // Transport::drained); and the seats thin spectators follow, as the server says
        std::map<uint8_t, std::vector<std::vector<uint8_t>>> sceneQueue_;
        uint32_t sceneSeats_ = 0;
        // the copy's drawing arriving (a thin spectator): its parts put together, every frame unpacked against the one before (so none
        // can be skipped), the newest kept for takeScene
        proto::SceneAssembly sceneIn_;
        scenezip::Unpacker sceneZip_;
        std::vector<uint8_t> scene_;
        uint32_t sceneFrame_ = 0;
        uint8_t sceneSeat_ = 0;
        bool sceneFresh_ = false;
        SceneStats sceneStats_;
        uint32_t snapshotAsked_ = kNoFrame;
        uint32_t snapshotFrame_ = kNoFrame, snapshotTotal_ = 0;   // the state arriving (late joiner)
        uint64_t snapshotRecvBytes_ = 0;
        std::vector<uint8_t> snapshot_;
        bool snapshotDone_ = false;
        // all of the arriving state's parts are in (snapshotPacked_): the network thread unpacks it between its polls (stepUnpack), and
        // only then is it done. snapshotGen_ counts the times the arriving state started over, so an unpacking of an older one is dropped
        std::vector<uint8_t> snapshotPacked_;
        bool snapshotPackedReady_ = false;
        uint64_t snapshotGen_ = 0;
        std::string snapshotRefusal_;   // why the last state was refused (statezip), or empty
        void resetSnapshot();           // the arriving state starts over (mu_ held)
        // the network thread's own: the state it unpacks, of which generation
        statezip::Unpacker unpacker_;
        std::vector<uint8_t> unpacking_;
        uint64_t unpackingGen_ = 0;
        bool unpackingActive_ = false;
        static constexpr size_t kUnpackStepBytes = 512u * 1024u;   // the most one step makes: a step holds the network loop only briefly
        void stepUnpack();
        void finishUnpack(std::vector<uint8_t> raw, const std::string &why);
        uint32_t takeover_ = kNoFrame;
        uint32_t demoted_ = kNoFrame;   // the frame its seat last went to the stream from (proto::Demote)
        bool demotedForGood_ = false;
        uint32_t stepFrom_ = kNoFrame;   // proto::Step (#124)
        uint8_t stepTo_ = 0;
        uint32_t repair_ = kNoFrame;   // the frame of the last Repair (its state differed from the copy's)
        bool repairPending_ = false;   // true between Repair and repaired(): keeps sealed inputs from being discarded before catch-up
        bool promoteStatePending_ = false;   // true between requestPromoteState() and restored(): accepts fresh copy state on demote retry
        uint32_t budget_ = 0;
        std::vector<bool> away_;                        // per player, from the server's Away messages
        bool dirty_ = false;
        Clock::time_point lastSend_{};
        uint32_t desyncFrame_ = 0xFFFFFFFFu;
    };
}
