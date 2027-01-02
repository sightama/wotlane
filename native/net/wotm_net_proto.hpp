// ABOUTME: Netcode protocol: binary match messages (ENet) and lobby text lines (TCP), with encoding and parsing.
// ABOUTME: No dependency on the game or on sockets; used by the client (wotm.exe), the server (wotm_server) and the tests.
#pragma once

#include "wotm_lockstep.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace wotm_net::proto
{
    constexpr uint16_t kProtocol = 5;   // 3: pad states carry mouse motion and camera settings; 4: Hash carries the 256 block hashes;
                                        // 5: the lobby carries saved map ids (stage) and skin ids (<monster>:<skin>)
    // The additive wire level (docs/ONLINE.md "Wire versions"): it moves when a message or an optional field is added, and kProtocol
    // only when a format changes. A client says its level in HELLO (wire=<n>; none: 0) and the server sends it only what that level
    // knows, so older retained builds keep playing on the newest server. 1: WELCOME carries the server's level (wire=<n>);
    // 2: the global world's members get WORLD lines; 3: a match's members get HOLD lines (who holds the match back, and why);
    // 4: world drop-in (MATCH bots= and join=1, and the SnapshotAsk, SnapshotPart, Ready and Takeover match messages), only in a
    // world fight whose members are all at 4; 5: spectators (the WATCH line, MATCH watch=1, MEMBERS watching=, WORLD and LOBBY
    // watching=, and Welcome with kWatcherSlot on the match connection of a client that asked to watch); 6: the server clock (MATCH
    // clock=1: the member's own inputs are proposals, and the server sends it its own seat's sealed inputs too); 7: thin spectators
    // (HELLO thin=1, MATCH thin=1, and the ScenePart match message: the server copy's drawing instead of inputs); 8: a thin spectator's
    // frames come packed with zstd against the frame before (wotm_net_scenezip.hpp); 9: a thin spectator follows a seat (SceneSeat), each
    // frame names the seat it is drawn for, and the server tells its copy every seat followed (SceneSeats); only a client at 9 is one;
    // 10: a thin player, a member that runs no game, holds a seat in a world fight on the server clock (MATCH thin=1 to a member, and
    // with join=1 no state: the seat is its own from its takeover once it says it is ready); 11: thin clients follow seats past 8 (SceneSeats
    // carries the whole mask after its first byte when a seat past 8 is followed, to a copy that said 11 in WireLevel), and a thin player
    // holds a seat past 8; 12: a joiner that runs the game starts on the stream (HELLO promote=1, MATCH join=1 thin=1 promote=1): seated
    // at once as a thin player, given the state all the same, and a member that runs the game from the frame it names (Promote);
    // 13: parked seats (MATCH park=<the game's players>, WOTM_NETPARK): a bots-off world fight seats every place and parks the free ones until a player takes
    // one (docs/investigacoes/2026-12-07/world-bots-off/README.md section 4); 14: monsters past 16; 15: seats past 16; 16: a private
    // match on the clock drops to 30 Hz mid-match (Step, StepSeen)
    constexpr int kWire = 16;
    constexpr int kWireDropIn = 4;
    constexpr int kWireWatch = 5;
    constexpr int kWireClock = 6;
    constexpr int kWireThin = 9;
    constexpr int kWireThinPlayer = 10;
    constexpr int kWireWideSeats = 11;
    constexpr int kWireStreamFirst = 12;
    constexpr int kWirePark = 13;
    constexpr int kWirePast16 = 14;   // MATCH past16=1: the client's game forms a fight past 16 monsters on the past-16 tables (WOTM_PAST16)
    constexpr int kWireSeatsPast16 = 15;   // seats 17 to kMaxSeats in a big-map fight of thin players (per-seat fields up to kMaxSeats)
    constexpr int kWireStepSwitch = 16;   // a private match on the clock drops to 30 Hz when a member's game cannot hold 60 (#124)
    constexpr const char *kWorldCode = "WRLD";   // the code of the global world's lobby
    constexpr int kSceneSeats = 32;   // the seats a server's copy draws for thin clients (its game views and chase cameras): a mask of 32
    constexpr int kSceneSeatsByte = 8;   // the seats in SceneSeats' first byte, all a client or copy below kWireWideSeats knows
    constexpr int kMaxPlayers = 16;   // 4 in the game's player slots and up to 12 in AI slots driven by the network (wotm_multi.inc); past 8 the world only
    // the seats a fight may have at most: kMaxPlayers, and in a big-map world fight whose players all draw the copy's stream (thin, at
    // kWireSeatsPast16) up to 30, the copy's game players and its AIs on the past-16 tables (ServerConfig::worldBigMapSeats)
    constexpr int kMaxSeats = 30;
    constexpr int kGameAiSlots = 12;   // the AIs the game holds (TheGame::m_monsters[4..15]): n seats need n - 12 of its players at least
    // the game's players in a parked fight (MATCH park=<n>, WOTM_NETPARK): its starters from seat 1, and at least the seats past the
    // game's AIs, 1 to 4. The seats after them are pad seats, which joiners take (docs/ONLINE.md "The global world")
    inline int parkedGamePlayers(int humans, int seats) { return std::clamp(std::max(humans, seats - kGameAiSlots), 1, 4); }
    constexpr uint16_t kDefaultPort = 7777;
    constexpr uint16_t kDefaultMasterPort = 7778;   // the master server (list of public servers, wotm_net_master.hpp)
    constexpr const char *kDefaultServer = "35.185.58.174:7777";   // the always-on shared game server (tools/net_lobby.py DEFAULT_SERVER,
                                                                   // tools/launcher LobbyClient.DefaultServer)
    constexpr size_t kMaxRun = 64;   // input frames per message (lockstep never leaves more than the delay pending)

    // ENet channels: reliable control (join, start, drop, hash, desync) and unacknowledged inputs (each packet resends whatever the
    // other side hasn't acknowledged yet, so losing one costs nothing)
    enum Channel : uint8_t
    {
        kControl = 0,
        kInputs = 1,
        kChannels = 2
    };

    enum class Type : uint8_t
    {
        None = 0,
        Join = 1,     // client -> server: lobby token and build identity
        Welcome,      // server -> client: player index and player count
        Reject,       // server -> client: reason, then the connection closes
        Start,        // server -> client: everyone arrived; input delay and names
        Input,        // client -> server: this player's inputs and what it has received from each player
        Inputs,       // server -> client: the others' inputs and what it has received from this client
        Hash,         // client -> server: state hash on a frame
        Desync,       // server -> client: the hashes for a frame differ; the match stops
        Drop,         // server -> client: a player left; neutral from a given frame
        Away,         // client -> server: this player's game went to the background or came back (a hidden browser tab);
                      // server -> client: the same for another player. Older peers ignore it
        Pace,         // server -> client: the input delay this player should move to (re-picked from the round trips during the
                      // match; the client steps toward it, wotm_lockstep.hpp LocalSchedule). Older peers ignore it and keep the
                      // Start delay, which stays in sync either way
        Rtt,          // server -> client: this player's round trip as the server measures it (a browser can't time the WebSocket
                      // pings itself), sent with every pace check. Older peers ignore it
        Window,       // client -> server: this PC's rollback budget, the frames it can run past its newest confirmed input (WOTM_ROLLBACK);
                      // the server cuts the others' delays by it (delayCut). An older server ignores it, so nobody's delay is cut
        // mid-fight drop-in (a world's bot seat taken by a late joiner; docs/investigacoes/2026-11-30/global-world-dropin):
        SnapshotAsk,  // server -> a member (the donor): save the state at the first confirmed frame at or after `frame` and send it
        SnapshotPart, // donor -> server -> joiner: one part of that saved state, in order
        Ready,        // joiner -> server: it has restored the snapshot and run the inputs since, to about the room's live frame
        Takeover,     // server -> joiner: its seat's inputs are its own from this frame (before it, the server's bot inputs)
        Score,        // the server's copy of a world fight -> server: every seat's kills and deaths (docs/investigacoes/2026-12-05/server-sim);
                      // a member's is never heard. Only clients send it, so it needs no wire level
        ScenePart,    // the server's copy -> server -> a thin spectator: one part of a frame of the copy's drawing (docs/investigacoes/
                      // 2026-12-06/thin-client), in order, for one seat's view; only a spectator at kWireThin that asked for it gets any
        SceneSeat,    // a thin spectator -> server: the seat it follows, whose frames it gets
        SceneSeats,   // server -> its copy: every seat thin spectators follow (a mask), so the copy draws a frame for each
        ThinStart,    // server -> a thin player joining a fight in progress (it takes no state): the inputs it gets start at this frame
        WireLevel,    // client -> server: the match connection's wire level, from kWireWideSeats (one that says none is below it: the server's
                      // copy has no lobby greeting). Only clients send it, so it needs no wire level
        Promote,      // a stream-first joiner -> server (kWireStreamFirst): its game holds the sealed frames; from this frame its seat is a
                      // member that runs the game (its hashes checked) instead of a thin player
        Demote,       // server -> a member at kWireStreamFirst that said demote=1, whose game fell behind the clock: from this frame its seat
                      // is a thin player's (it samples on a thin player's schedule and draws the copy's stream of its seat) until a Promote,
                      // or for the rest of the fight (`stays`: no Promote is taken)
        Repair,       // server -> a member that said repair=1 in its HELLO: its state differed from the copy's on `frame` (`detail`: the
                      // blocks); the copy's state follows (SnapshotPart, as a joiner's) for it to load, and its hashes are checked as a
                      // joiner's until they match again. Only such a client gets it, so it needs no wire level
        Repaired,     // a member being repaired -> server: its game loaded the copy's state of `frame` (Repair) and runs on from it; its hashes
                      // from that frame are checked as a joiner's. Only such a client sends it, so it needs no wire level
        Step,         // server -> every member and watcher of a private match on the clock, all at kWireStepSwitch (#124): from `frame`
                      // every frame is `step` fields (the game's 30 Hz mode at 2), because a member's game cannot hold the rate
        StepSeen,     // a member or watcher -> server: it has the Step of `frame`; until then it gets no inputs it could run that frame with
    };

    struct Join
    {
        uint16_t protocol = kProtocol;
        std::string token, buildId, configHash, name;
    };
    // a spectator's Welcome names no seat: player is kWatcherSlot (only a client that asked to watch, ClientConfig::watch, takes it)
    constexpr uint8_t kWatcherSlot = 0xFF;
    struct Welcome
    {
        uint8_t player = 0, players = 0;
    };
    struct Reject
    {
        std::string reason;
    };
    struct Start
    {
        uint32_t delay = 0;
        std::vector<std::string> names;
    };
    struct InputRun
    {
        uint8_t player = 0;
        uint32_t first = 0;
        std::vector<PadState> states;
    };
    struct Input
    {
        std::vector<uint32_t> acks;   // per player: first frame this client doesn't have yet
        InputRun own;
    };
    struct Inputs
    {
        uint32_t ackOwn = 0;          // first frame of this client's own input the server doesn't have yet
        std::vector<InputRun> runs;
    };
    constexpr size_t kHashBlocks = 256;   // the 128 KB blocks of the lower 32 MB the total covers
    struct Hash
    {
        uint32_t frame = 0;
        uint64_t hash = 0;
        std::vector<uint64_t> blocks;   // the 256 hashes of the 128 KB blocks the total came from (empty: only the total), so a
                                        // desync names the memory block, not just the PC (wotm_sync.inc netHash, server checkHashes)
    };
    struct Desync
    {
        uint32_t frame = 0;
        std::string detail;
    };
    struct Repair
    {
        uint32_t frame = 0;
        std::string detail;
    };
    struct Repaired
    {
        uint32_t frame = 0;
    };
    struct Drop
    {
        uint8_t player = 0;
        uint32_t frame = 0;
    };
    struct Away
    {
        uint8_t player = 0;   // the server fills it in; a client sends its own slot as 0
        bool away = false;
    };
    struct Pace
    {
        uint32_t delay = 0;
    };
    struct Rtt
    {
        uint32_t ms = 0;
    };
    // the most frames a PC may run past its newest confirmed input (WOTM_ROLLBACK's cap) in lockstep, where its window cuts the other
    // players' delays (delayCut), and on the server clock, where it lowers its own delay only: there 6 frames bring a 150 ms round trip
    // to no delay over offline (clock::adviseDelay)
    constexpr uint8_t kMaxWindow = 3;
    constexpr uint8_t kMaxClockWindow = 6;
    struct Window
    {
        uint8_t frames = 0;
    };
    struct SnapshotAsk
    {
        uint32_t frame = 0;
    };
    // a saved state travels in parts of at most kSnapshotPartBytes, the whole at most kMaxSnapshot (it comes from another player's
    // machine, so the reader refuses anything past those bounds; a world fight's state is 2 to 7 MB, and the server holds up to three
    // donors' copies while it compares them)
    constexpr uint32_t kSnapshotPartBytes = 32u * 1024u, kMaxSnapshot = 16u * 1024u * 1024u;
    struct SnapshotPart
    {
        uint32_t frame = 0;    // the frame the state was saved at
        uint32_t total = 0;    // bytes in the whole snapshot
        uint32_t offset = 0;   // where this part's bytes go
        std::vector<uint8_t> data;
    };
    // a frame of the copy's drawing (a recorded wotm::Snapshot, native/runtime/wotm_thin.inc) travels in parts of at most
    // kSnapshotPartBytes, the whole at most kMaxScene
    constexpr uint32_t kMaxScene = 2u * 1024u * 1024u;
    struct ScenePart
    {
        uint32_t frame = 0;    // the copy's game frame
        uint32_t total = 0;    // bytes in the whole frame
        uint32_t offset = 0;   // where this part's bytes go
        std::vector<uint8_t> data;
        uint8_t seat = 0;      // whose view the frame is drawn for
    };
    struct SceneSeat
    {
        uint8_t seat = 0;
    };
    struct SceneSeats
    {
        uint32_t seats = 0;   // bit n: seat n is followed
    };
    struct ThinStart
    {
        uint32_t frame = 0;
    };
    struct Promote
    {
        uint32_t frame = 0;
    };
    struct Demote
    {
        uint32_t frame = 0;
        uint8_t stays = 0;
    };
    struct WireLevel
    {
        uint8_t level = 0;
    };
    struct Ready
    {
        uint32_t frame = 0;   // the joiner's frame when it says so
    };
    struct Takeover
    {
        uint32_t frame = 0;
    };
    struct Score
    {
        uint32_t frame = 0;                    // the frame the fight book says this at
        std::vector<uint16_t> kills, deaths;   // per seat, the same count (at most kMaxSeats)
    };

    class Writer
    {
    public:
        explicit Writer(Type t) { u8(static_cast<uint8_t>(t)); }
        void u8(uint8_t v) { b_.push_back(v); }
        void u16(uint16_t v) { u8(static_cast<uint8_t>(v)), u8(static_cast<uint8_t>(v >> 8)); }
        void u32(uint32_t v) { u16(static_cast<uint16_t>(v)), u16(static_cast<uint16_t>(v >> 16)); }
        void u64(uint64_t v) { u32(static_cast<uint32_t>(v)), u32(static_cast<uint32_t>(v >> 32)); }
        void str(const std::string &s)
        {
            const size_t n = std::min<size_t>(s.size(), 255u);
            u8(static_cast<uint8_t>(n));
            b_.insert(b_.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
        }
        void pad(const PadState &s)
        {
            u16(s.buttons), u8(s.rx), u8(s.ry), u8(s.lx), u8(s.ly);
            u16(static_cast<uint16_t>(s.mouseX)), u16(static_cast<uint16_t>(s.mouseY)), u16(s.cam);
        }
        // a state equal to the previous one costs 1 byte (0); a new one, 1 + 12 bytes
        void run(const InputRun &r)
        {
            const size_t n = std::min(r.states.size(), kMaxRun);
            u8(r.player), u32(r.first), u8(static_cast<uint8_t>(n));
            for (size_t i = 0; i < n; ++i)
            {
                const bool same = i > 0 && r.states[i] == r.states[i - 1];
                u8(same ? 0u : 1u);
                if (!same)
                    pad(r.states[i]);
            }
        }
        std::vector<uint8_t> take() { return std::move(b_); }

    private:
        std::vector<uint8_t> b_;
    };

    class Reader
    {
    public:
        Reader(const std::vector<uint8_t> &b, Type expected) : p_(b.data()), e_(b.data() + b.size())
        {
            ok_ = u8() == static_cast<uint8_t>(expected);
        }
        bool ok() const { return ok_; }
        bool done() const { return ok_ && p_ == e_; }
        uint8_t u8()
        {
            if (p_ >= e_)
            {
                ok_ = false;
                return 0;
            }
            return *p_++;
        }
        uint16_t u16()
        {
            const uint16_t lo = u8();
            return static_cast<uint16_t>(lo | (u8() << 8));
        }
        uint32_t u32()
        {
            const uint32_t lo = u16();
            return lo | (static_cast<uint32_t>(u16()) << 16);
        }
        uint64_t u64()
        {
            const uint64_t lo = u32();
            return lo | (static_cast<uint64_t>(u32()) << 32);
        }
        std::string str()
        {
            const size_t n = u8();
            if (static_cast<size_t>(e_ - p_) < n)
            {
                ok_ = false;
                return {};
            }
            std::string s(reinterpret_cast<const char *>(p_), n);
            p_ += n;
            return s;
        }
        std::vector<uint8_t> bytes(size_t n)
        {
            if (static_cast<size_t>(e_ - p_) < n)
            {
                ok_ = false;
                return {};
            }
            std::vector<uint8_t> v(p_, p_ + n);
            p_ += n;
            return v;
        }
        PadState pad()
        {
            PadState s;
            s.buttons = u16();
            s.rx = u8(), s.ry = u8(), s.lx = u8(), s.ly = u8();
            s.mouseX = static_cast<int16_t>(u16()), s.mouseY = static_cast<int16_t>(u16());
            s.cam = u16();
            return s;
        }
        InputRun run()
        {
            InputRun r;
            r.player = u8();
            r.first = u32();
            const size_t n = u8();
            for (size_t i = 0; i < n && ok_; ++i)
            {
                const uint8_t kind = u8();
                if (kind == 0u && !r.states.empty())
                    r.states.push_back(r.states.back());
                else if (kind == 1u)
                    r.states.push_back(pad());
                else
                    ok_ = false;
            }
            return r;
        }

    private:
        const uint8_t *p_, *e_;
        bool ok_ = true;
    };

    inline Type typeOf(const std::vector<uint8_t> &b) { return b.empty() ? Type::None : static_cast<Type>(b[0]); }

    inline std::vector<uint8_t> encode(const Join &m)
    {
        Writer w(Type::Join);
        w.u16(m.protocol), w.str(m.token), w.str(m.buildId), w.str(m.configHash), w.str(m.name);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Join &m)
    {
        Reader r(b, Type::Join);
        m.protocol = r.u16(), m.token = r.str(), m.buildId = r.str(), m.configHash = r.str(), m.name = r.str();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Welcome &m)
    {
        Writer w(Type::Welcome);
        w.u8(m.player), w.u8(m.players);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Welcome &m)
    {
        Reader r(b, Type::Welcome);
        m.player = r.u8(), m.players = r.u8();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Reject &m)
    {
        Writer w(Type::Reject);
        w.str(m.reason);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Reject &m)
    {
        Reader r(b, Type::Reject);
        m.reason = r.str();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Start &m)
    {
        Writer w(Type::Start);
        w.u32(m.delay), w.u8(static_cast<uint8_t>(m.names.size()));
        for (const std::string &n : m.names)
            w.str(n);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Start &m)
    {
        Reader r(b, Type::Start);
        m.delay = r.u32();
        const size_t n = r.u8();
        m.names.clear();
        for (size_t i = 0; i < n && r.ok(); ++i)
            m.names.push_back(r.str());
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Input &m)
    {
        Writer w(Type::Input);
        w.u8(static_cast<uint8_t>(m.acks.size()));
        for (uint32_t a : m.acks)
            w.u32(a);
        w.run(m.own);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Input &m)
    {
        Reader r(b, Type::Input);
        const size_t n = r.u8();
        m.acks.clear();
        for (size_t i = 0; i < n && r.ok(); ++i)
            m.acks.push_back(r.u32());
        m.own = r.run();
        return r.done() && n <= static_cast<size_t>(kMaxSeats);
    }

    inline std::vector<uint8_t> encode(const Inputs &m)
    {
        Writer w(Type::Inputs);
        w.u32(m.ackOwn), w.u8(static_cast<uint8_t>(m.runs.size()));
        for (const InputRun &run : m.runs)
            w.run(run);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Inputs &m)
    {
        Reader r(b, Type::Inputs);
        m.ackOwn = r.u32();
        const size_t n = r.u8();
        m.runs.clear();
        for (size_t i = 0; i < n && r.ok(); ++i)
            m.runs.push_back(r.run());
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Hash &m)
    {
        Writer w(Type::Hash);
        w.u32(m.frame), w.u64(m.hash), w.u16(static_cast<uint16_t>(m.blocks.size()));
        for (uint64_t h : m.blocks)
            w.u64(h);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Hash &m)
    {
        Reader r(b, Type::Hash);
        m.frame = r.u32(), m.hash = r.u64();
        const size_t n = r.u16();
        if (n > 2 * kHashBlocks)   // the lower 32 MB and the RAM above it: the server compares the blocks pairwise
            return false;
        m.blocks.clear();
        for (size_t i = 0; i < n && r.ok(); ++i)
            m.blocks.push_back(r.u64());
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Desync &m)
    {
        Writer w(Type::Desync);
        w.u32(m.frame), w.str(m.detail);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Desync &m)
    {
        Reader r(b, Type::Desync);
        m.frame = r.u32(), m.detail = r.str();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const Repair &m)
    {
        Writer w(Type::Repair);
        w.u32(m.frame), w.str(m.detail);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Repair &m)
    {
        Reader r(b, Type::Repair);
        m.frame = r.u32(), m.detail = r.str();
        return r.done();
    }
    struct Step
    {
        uint32_t frame = 0;
        uint8_t step = 0;   // fields per frame from `frame`: 1 or 2
    };
    struct StepSeen
    {
        uint32_t frame = 0;
    };
    inline std::vector<uint8_t> encode(const Step &m)
    {
        Writer w(Type::Step);
        w.u32(m.frame), w.u8(m.step);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Step &m)
    {
        Reader r(b, Type::Step);
        m.frame = r.u32(), m.step = r.u8();
        return r.done() && (m.step == 1 || m.step == 2);
    }
    inline std::vector<uint8_t> encode(const StepSeen &m)
    {
        Writer w(Type::StepSeen);
        w.u32(m.frame);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, StepSeen &m)
    {
        Reader r(b, Type::StepSeen);
        m.frame = r.u32();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const Repaired &m)
    {
        Writer w(Type::Repaired);
        w.u32(m.frame);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Repaired &m)
    {
        Reader r(b, Type::Repaired);
        m.frame = r.u32();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Drop &m)
    {
        Writer w(Type::Drop);
        w.u8(m.player), w.u32(m.frame);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Drop &m)
    {
        Reader r(b, Type::Drop);
        m.player = r.u8(), m.frame = r.u32();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Away &m)
    {
        Writer w(Type::Away);
        w.u8(m.player), w.u8(m.away ? 1u : 0u);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Away &m)
    {
        Reader r(b, Type::Away);
        m.player = r.u8(), m.away = r.u8() != 0;
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Pace &m)
    {
        Writer w(Type::Pace);
        w.u32(m.delay);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Pace &m)
    {
        Reader r(b, Type::Pace);
        m.delay = r.u32();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Rtt &m)
    {
        Writer w(Type::Rtt);
        w.u32(m.ms);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Rtt &m)
    {
        Reader r(b, Type::Rtt);
        m.ms = r.u32();
        return r.done();
    }

    inline std::vector<uint8_t> encode(const Window &m)
    {
        Writer w(Type::Window);
        w.u8(m.frames);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Window &m)
    {
        Reader r(b, Type::Window);
        m.frames = std::min(r.u8(), kMaxClockWindow);   // lockstep takes 3 of it at most (delayCut)
        return r.done();
    }

    // the drop-in messages that carry one frame number
    template <class M, Type T> std::vector<uint8_t> encodeFrame(const M &m)
    {
        Writer w(T);
        w.u32(m.frame);
        return w.take();
    }
    template <class M, Type T> bool decodeFrame(const std::vector<uint8_t> &b, M &m)
    {
        Reader r(b, T);
        m.frame = r.u32();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const SnapshotAsk &m) { return encodeFrame<SnapshotAsk, Type::SnapshotAsk>(m); }
    inline bool decode(const std::vector<uint8_t> &b, SnapshotAsk &m) { return decodeFrame<SnapshotAsk, Type::SnapshotAsk>(b, m); }
    inline std::vector<uint8_t> encode(const Ready &m) { return encodeFrame<Ready, Type::Ready>(m); }
    inline bool decode(const std::vector<uint8_t> &b, Ready &m) { return decodeFrame<Ready, Type::Ready>(b, m); }
    inline std::vector<uint8_t> encode(const Takeover &m) { return encodeFrame<Takeover, Type::Takeover>(m); }
    inline bool decode(const std::vector<uint8_t> &b, Takeover &m) { return decodeFrame<Takeover, Type::Takeover>(b, m); }

    inline std::vector<uint8_t> encode(const Score &m)
    {
        Writer w(Type::Score);
        w.u32(m.frame);
        const size_t n = std::min({m.kills.size(), m.deaths.size(), static_cast<size_t>(kMaxSeats)});
        w.u8(static_cast<uint8_t>(n));
        for (size_t i = 0; i < n; ++i)
            w.u16(m.kills[i]), w.u16(m.deaths[i]);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Score &m)
    {
        Reader r(b, Type::Score);
        m.frame = r.u32();
        const uint8_t n = r.u8();
        if (n > kMaxSeats)
            return false;
        m.kills.resize(n), m.deaths.resize(n);
        for (size_t i = 0; i < n; ++i)
            m.kills[i] = r.u16(), m.deaths[i] = r.u16();
        return r.done();
    }

    // a part of a whole that travels in pieces (a saved state, a frame of the copy's drawing): `maxTotal` bounds the whole
    // a scene part names its seat first
    template <class P, Type T> std::vector<uint8_t> encodePart(const P &m)
    {
        Writer w(T);
        if constexpr (std::is_same_v<P, ScenePart>)
            w.u8(m.seat);
        w.u32(m.frame), w.u32(m.total), w.u32(m.offset), w.u32(static_cast<uint32_t>(m.data.size()));
        std::vector<uint8_t> out = w.take();
        out.insert(out.end(), m.data.begin(), m.data.end());
        return out;
    }
    template <class P, Type T, uint32_t maxTotal> bool decodePart(const std::vector<uint8_t> &b, P &m)
    {
        Reader r(b, T);
        if constexpr (std::is_same_v<P, ScenePart>)
            if ((m.seat = r.u8()) >= kMaxSeats)
                return false;
        m.frame = r.u32(), m.total = r.u32(), m.offset = r.u32();
        const uint32_t n = r.u32();
        if (!r.ok() || m.total > maxTotal || n > kSnapshotPartBytes || m.offset > m.total || n > m.total - m.offset)
            return false;
        m.data = r.bytes(n);
        return r.done();
    }
    inline std::vector<uint8_t> encode(const SnapshotPart &m) { return encodePart<SnapshotPart, Type::SnapshotPart>(m); }
    inline bool decode(const std::vector<uint8_t> &b, SnapshotPart &m) { return decodePart<SnapshotPart, Type::SnapshotPart, kMaxSnapshot>(b, m); }
    inline std::vector<uint8_t> encode(const ScenePart &m) { return encodePart<ScenePart, Type::ScenePart>(m); }
    inline bool decode(const std::vector<uint8_t> &b, ScenePart &m) { return decodePart<ScenePart, Type::ScenePart, kMaxScene>(b, m); }
    inline std::vector<uint8_t> encode(const SceneSeat &m)
    {
        Writer w(Type::SceneSeat);
        w.u8(m.seat);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, SceneSeat &m)
    {
        Reader r(b, Type::SceneSeat);
        m.seat = r.u8();
        return r.done() && m.seat < kSceneSeats && m.seat < kMaxSeats;
    }
    inline std::vector<uint8_t> encode(const ThinStart &m)
    {
        Writer w(Type::ThinStart);
        w.u32(m.frame);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, ThinStart &m)
    {
        Reader r(b, Type::ThinStart);
        m.frame = r.u32();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const Promote &m)
    {
        Writer w(Type::Promote);
        w.u32(m.frame);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Promote &m)
    {
        Reader r(b, Type::Promote);
        m.frame = r.u32();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const Demote &m)
    {
        Writer w(Type::Demote);
        w.u32(m.frame), w.u8(m.stays);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, Demote &m)
    {
        Reader r(b, Type::Demote);
        m.frame = r.u32(), m.stays = r.u8();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const WireLevel &m)
    {
        Writer w(Type::WireLevel);
        w.u8(m.level);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, WireLevel &m)
    {
        Reader r(b, Type::WireLevel);
        m.level = r.u8();
        return r.done();
    }
    inline std::vector<uint8_t> encode(const SceneSeats &m)
    {
        Writer w(Type::SceneSeats);
        w.u8(static_cast<uint8_t>(m.seats));
        if (m.seats >> kSceneSeatsByte)   // a seat past 8 (kWireWideSeats): the whole mask follows
            w.u32(m.seats);
        return w.take();
    }
    inline bool decode(const std::vector<uint8_t> &b, SceneSeats &m)
    {
        Reader r(b, Type::SceneSeats);
        m.seats = r.u8();
        if (r.done())
            return true;
        const uint32_t whole = r.u32();
        if (!r.done() || static_cast<uint8_t>(whole) != m.seats)
            return false;
        m.seats = whole;
        return true;
    }

    // a frame of the copy's drawing in the parts it travels in
    inline std::vector<ScenePart> splitScene(uint32_t frame, const std::vector<uint8_t> &bytes, uint8_t seat = 0)
    {
        std::vector<ScenePart> out;
        const uint32_t total = static_cast<uint32_t>(bytes.size());
        for (uint32_t at = 0; at < total || out.empty(); at += kSnapshotPartBytes)
        {
            const uint32_t n = std::min(kSnapshotPartBytes, total - at);
            out.push_back({frame, total, at, std::vector<uint8_t>(bytes.begin() + at, bytes.begin() + at + n), seat});
        }
        return out;
    }

    // The newest frame of the copy's drawing, put back together from its parts: a part of a newer frame drops an older one still
    // coming, and a part out of place (a gap, another total, an older frame) drops the frame it belongs to. A receiver draws only the
    // newest frame, so nothing is ever waited for
    class SceneAssembly
    {
    public:
        // true once this part completes its frame
        bool add(const ScenePart &p)
        {
            if ((done_ != kNone && p.frame <= done_) || (frame_ != kNone && p.frame < frame_))
                return false;
            if (p.frame != frame_ || p.offset == 0)
            {
                if (p.offset != 0)
                    return drop();
                frame_ = p.frame, total_ = p.total;
                bytes_.clear();
            }
            if (p.total != total_ || p.offset != bytes_.size())
                return drop();
            bytes_.insert(bytes_.end(), p.data.begin(), p.data.end());
            if (bytes_.size() < total_)
                return false;
            done_ = frame_, complete_ = std::move(bytes_), fresh_ = true;
            frame_ = kNone, bytes_.clear();
            return true;
        }
        // the newest complete frame, once: false when there is none newer than the last one taken
        bool take(uint32_t &frame, std::vector<uint8_t> &bytes)
        {
            if (!fresh_)
                return false;
            frame = done_, bytes = complete_, fresh_ = false;
            return true;
        }

    private:
        static constexpr uint32_t kNone = 0xFFFFFFFFu;
        bool drop()
        {
            frame_ = kNone, bytes_.clear();
            return false;
        }
        uint32_t frame_ = kNone, total_ = 0, done_ = kNone;
        std::vector<uint8_t> bytes_, complete_;
        bool fresh_ = false;
    };

    // fields per game frame (WOTM_FIXEDSTEP) in a match of this many players: 3 or more, or a member whose device can't compute 60 game
    // frames a second (a phone, HELLO hz=30), switch the game to its own 30 Hz mode. A frame is always one step of game time, so a
    // device that falls short of the rate slows the game itself for everyone; at 30 Hz it does half the frames for the same time
    inline int matchStep(int players, bool halfRateMember) { return players >= 3 || halfRateMember ? 2 : 1; }
    inline double frameMs(int step) { return step * 1000.0 / 60.0; }
    // the frames before `upTo` that span `ms` (a spectate delay), each frame by its own period: `step` fields each, or across a switch of
    // the step (#124, Step) `before` fields each before frame `from` and `after` from it (from: 0xFFFFFFFF, none)
    // the ms frames [first, end) take, each by its own period, with the same arguments as framesSpanning (0 when end is not past first)
    inline double spanMs(uint32_t first, uint32_t end, int step, uint32_t from = 0xFFFFFFFFu, int before = 0, int after = 0)
    {
        if (end <= first)
            return 0.0;
        if (from == 0xFFFFFFFFu)
            return (end - first) * frameMs(step);
        const uint32_t split = std::min(std::max(from, first), end);   // the frames before it at `before`, the rest at `after`
        return (split - first) * frameMs(before) + (end - split) * frameMs(after);
    }
    inline uint32_t framesSpanning(double ms, uint32_t upTo, int step, uint32_t from = 0xFFFFFFFFu, int before = 0, int after = 0)
    {
        // whole frames, rounded up (never a delay shorter than asked; the epsilon keeps 2000 / 16.67 at 120)
        auto frames = [](double span, int fields) { return static_cast<uint32_t>(std::ceil(span / frameMs(fields) - 1e-9)); };
        if (from == 0xFFFFFFFFu || upTo <= from)
            return frames(ms, from == 0xFFFFFFFFu ? step : before);
        const uint32_t past = upTo - from;   // the frames from the switch, at the new period
        if (past * frameMs(after) >= ms)
            return frames(ms, after);
        return past + frames(ms - past * frameMs(after), before);
    }
    // The address of a lobby client for the owner's removals: the TCP peer's, except behind the proxy on this machine (a loopback peer),
    // where it is what the proxy says in its headers (may be empty). Kept in memory only, and "" means unknown: the ban falls back to the name.
    inline std::string clientAddress(const std::string &peerIp, const std::string &forwarded)
    {
        return peerIp == "127.0.0.1" ? forwarded : peerIp;
    }
    // a phone's or tablet's browser, from its lobby WebSocket's User-Agent: the server's own check, so a phone plays at 30 Hz even
    // when its page did not say hz=30 (an old page in the browser's memory, a pad as its input)
    inline bool halfRateUserAgent(std::string_view ua)
    {
        return ua.find("Android") != std::string_view::npos || ua.find("Mobile") != std::string_view::npos ||
               ua.find("iPhone") != std::string_view::npos || ua.find("iPad") != std::string_view::npos;
    }

    // Input delay (frames) of `player`, from each player's round trip to the server (ms, the level of the recent ones: RttWindow):
    // the input goes to the server and from there to every other player, so its path is half its own round trip plus half the
    // slowest other player's, plus kDelayMarginMs for sending and handling. Clamped to 1..15.
    constexpr double kDelayMarginMs = 3.0;
    // the path in frames (0 when nobody else is there to reach)
    inline double pathFrames(const std::vector<uint32_t> &rttMs, size_t player, double frameMs)
    {
        uint32_t other = 0;
        bool alone = true;
        for (size_t q = 0; q < rttMs.size(); ++q)
            if (q != player)
                other = std::max(other, rttMs[q]), alone = false;
        if (alone || player >= rttMs.size())
            return 0.0;
        return ((rttMs[player] + other) / 2.0 + kDelayMarginMs) / frameMs;
    }
    constexpr double kMaxDelayFrames = 15.0;
    inline uint32_t framesFor(double frames) { return static_cast<uint32_t>(std::clamp(std::ceil(frames - 1e-9), 1.0, kMaxDelayFrames)); }
    // True when the path to the others is longer than the delay can cover (kMaxDelayFrames) and this member's round trip is the longest one
    // (or tied), so the long path is its doing: a near member next to a far one shares the path but not the blame
    inline bool overDelayCap(const std::vector<uint32_t> &rttMs, size_t player, double frameMs)
    {
        if (player >= rttMs.size() || pathFrames(rttMs, player, frameMs) <= kMaxDelayFrames)
            return false;
        for (size_t q = 0; q < rttMs.size(); ++q)
            if (q != player && rttMs[q] > rttMs[player])
                return false;
        return true;
    }
    inline uint32_t playerDelay(const std::vector<uint32_t> &rttMs, size_t player, double frameMs)
    {
        return framesFor(pathFrames(rttMs, player, frameMs));
    }

    // The delay to advise a player whose delay is `current` during the match: it rises as soon as the path for the rise levels needs
    // another frame, and falls once the path for the fall levels (RttWindow) leaves kDelayFallMarginFrames to spare at the lower delay,
    // so neither a ping sitting on a frame boundary nor spikes that keep coming move it back and forth
    constexpr double kDelayFallMarginFrames = 0.2;
    inline uint32_t adviseDelay(uint32_t current, const std::vector<uint32_t> &riseMs, const std::vector<uint32_t> &fallMs, size_t player,
                                double frameMs)
    {
        const uint32_t up = framesFor(pathFrames(riseMs, player, frameMs)),
                       down = framesFor(pathFrames(fallMs, player, frameMs) + kDelayFallMarginFrames);
        return up >= current ? up : std::min(current, down);
    }
    inline uint32_t adviseDelay(uint32_t current, const std::vector<uint32_t> &rttMs, size_t player, double frameMs)
    {
        return adviseDelay(current, rttMs, rttMs, player, frameMs);
    }

    // Rollback (Window): a player's input applied k frames sooner reaches every other PC k frames late, and each of those PCs redoes the
    // frames it ran on a prediction. So the frames a player's delay is cut by are the smallest budget among the other players still in
    // the match (0 when one declared none, or nobody else is there), kMaxWindow at most: a bigger one would cut everyone else's delay to
    // 1 frame
    inline uint32_t delayCut(const std::vector<uint32_t> &budgets, const std::vector<bool> &active, size_t player)
    {
        uint32_t cut = 0;
        bool any = false;
        for (size_t j = 0; j < budgets.size() && j < active.size(); ++j)
        {
            if (j == player || !active[j])
                continue;
            cut = any ? std::min(cut, budgets[j]) : budgets[j];
            any = true;
        }
        return std::min(cut, static_cast<uint32_t>(kMaxWindow));
    }
    // a delay less the cut, never under 1 frame (a sample always applies at least one frame later)
    inline uint32_t cutDelay(uint32_t delay, uint32_t cut) { return delay > cut + 1u ? delay - cut : 1u; }

    // the delay everyone starts with (the frames before it are neutral for every player): the largest player's, and at least 2,
    // since a browser's ping is 0 until its first pong (the advice brings a LAN player down to 1 during the match)
    inline uint32_t startDelay(const std::vector<uint32_t> &rttMs, double frameMs)
    {
        uint32_t d = 2;
        for (size_t p = 0; p < rttMs.size(); ++p)
            d = std::max(d, playerDelay(rttMs, p, frameMs));
        return d;
    }

    // A player's round trip as the delay sees it, from their last kSamples round trips (8 s at the server's 500 ms). The delay rises
    // for the level they stay at or under 4/5 of the time (riseLevel: 3 high samples of 16 are left out, so a short spike costs the
    // others a short wait instead of a frame of delay for everyone, and a lasting rise counts once it holds for 4 samples, 2 s), and
    // falls only for the level all but one stay at or under (fallLevel), so spikes that keep coming hold the delay up instead of
    // moving it up and down. While the window fills, fewer samples are left out (the first ones count at their high end)
    class RttWindow
    {
    public:
        static constexpr size_t kSamples = 16;
        void add(uint32_t ms)
        {
            samples_[at_] = ms;
            at_ = (at_ + 1) % kSamples;
            n_ = std::min(n_ + 1, kSamples);
        }
        uint32_t riseLevel() const { return highestBut(n_ * 3 / kSamples); }
        uint32_t fallLevel() const { return highestBut(n_ / kSamples); }
        // how far the worst round trips (all but the highest one) rise above the base one: a spike that lasts for seconds shows, a
        // round trip that sits high does not (the input delay covers that); 0 with no samples
        uint32_t spreadMs() const { return n_ == 0 ? 0u : fallLevel() - baseMs(); }
        // the base round trip: what the path costs when it is not spiking, the fourth lowest of 16 samples, which spikes in up to three
        // quarters of the window do not move; 0 with no samples
        uint32_t baseMs() const { return highestBut(n_ * 3 / 4); }
        // no round trip has been sampled yet (baseMs is then 0, as it is on a path that really costs nothing)
        bool empty() const { return n_ == 0; }

    private:
        // the highest sample once the `skip` highest are left out
        uint32_t highestBut(size_t skip) const
        {
            if (n_ == 0)
                return 0;
            uint32_t sorted[kSamples];
            std::copy(samples_, samples_ + n_, sorted);
            std::sort(sorted, sorted + n_);
            return sorted[n_ - 1 - std::min(skip, n_ - 1)];
        }

        uint32_t samples_[kSamples] = {};
        size_t at_ = 0, n_ = 0;
    };

    // ---- lobby (TCP, one text line per message) ----
    // Whoever creates the lobby is the owner: only the owner changes the stage, wins and modifiers and starts the match; if the owner leaves, the
    // next member becomes owner. The lobby has a 4-letter code (to join without the list) and may have a password. Members stay in it
    // during the match and, when the match ends (everyone has left it: QUIT closes the game), it goes back to waiting with the same
    // members. An empty lobby closes.
    // client: HELLO <protocol> <build> [hz=30] [rejoin=1] [wire=<n>] [path=direct|proxied|fallback] [country=<XX>] [ram=<MB>] | LIST | CREATE <lobby> <name> <monster> [password] | JOIN <code> <name> <monster> [password] |
    //         SET [stage=<stage>] [wins=<wins>] [mods=<list>] | MONSTER <monster> (any member, while the lobby waits) | START | LEAVE |
    //         CHAT <text> (printable text up to kMaxChatBytes, kChatBurst lines per kChatWindowMs, only while the lobby waits) |
    //         KICK <name> | OWNER <name> (owner only, while the lobby waits: remove a member, who can't join this lobby again for a while;
    //         hand the lobby to a member) | HEALTH <own fps> <work ms> <hz> [sw] | HEALTH sw (how this device ran its last match, and
    //         "sw" when its browser draws WebGL in software, shown to the lobby; an older server refuses the "sw" forms with an ERROR) |
    //         DIAG <key=value>... (a page's diagnostics report, at any time after HELLO: never answered, never relayed; see wotm_net_diag.hpp;
    //         an older server answers "ERROR unknown command: DIAG", which a client that sends it ignores)
    // server: WELCOME <open lobbies> [wire=<n>] (to a client at level 1 or above) | LOBBY <code> <waiting|playing> <n>/<max> <open|locked> <lobby> <owner> <names,...|-> |
    //         END | CREATED <code> | JOINED <code> | LEFT <code> | SETTINGS <code> stage=<stage> wins=<wins> mods=<list> | CHAT <code> <name> <text> |
    //         MEMBERS <code> <owner> <name:monster,...> |
    //         KICKED <code> <seconds> (this member was removed; the seconds are the ban) |
    //         IDLE <code> <minutes> (this world member or watcher did nothing for that long and was taken out; a client that doesn't
    //         know it ignores it) |
    //         HEALTH <code> <name:fps:work_ms:hz[:sw],...> (every second with PINGS, for the members that sent one; "-" for numbers not
    //         measured yet) |
    //         HOLD <code> <slot|-> [connection|device] (to a client at level 3, in a match: the seat the others keep waiting on and what it
    //         looks like; - when nobody) |
    //         PINGS <code> <name:ms|name:->,... (every second while the lobby waits; - for a member the server can't measure, a TCP one) | MATCH <key=value>... | ERROR <text>
    // <monster> is "<number>" or "<number>:<skin id>" (Pick); <stage> is a stage number or a saved map's id (validStage)
    constexpr int kMaxWins = 99;
    constexpr size_t kMaxChatBytes = 200;   // a lobby chat line is cut to this many bytes
    constexpr int kChatBurst = 5, kChatWindowMs = 10000;   // a member may send this many lines per window
    constexpr int kDiagBurst = 10, kDiagWindowMs = 10000;  // a connection may send this many DIAG lines per window (a page sends 1 every 5 s)
    constexpr const char *kCodeLetters = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // no I, O, 0 or 1 (easily confused when reading the code aloud)
    inline std::vector<std::string> words(const std::string &line)
    {
        std::vector<std::string> out;
        size_t i = 0;
        while (i < line.size())
        {
            while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])))
                ++i;
            size_t j = i;
            while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j])))
                ++j;
            if (j > i)
                out.push_back(line.substr(i, j - i));
            i = j;
        }
        return out;
    }

    inline std::map<std::string, std::string> keyValues(const std::vector<std::string> &w)
    {
        std::map<std::string, std::string> kv;
        for (const std::string &s : w)
            if (const size_t eq = s.find('='); eq != std::string::npos && eq > 0)
                kv[s.substr(0, eq)] = s.substr(eq + 1);
        return kv;
    }

    // The path a connection took to the server, "direct" (the hostname that skips Cloudflare), "proxied" (through it) or "fallback" (a page that
    // meant the direct one and arrived through Cloudflare), "" when unknown. The connection is the evidence: Cloudflare's country header (`cfCountry`),
    // then the hostname it asked for (`host`, first label "ws"); the page's claim (HELLO path=) only fills in when there is neither (a local test)
    inline std::string resolveVia(const std::string &claim, const std::string &host, const std::string &cfCountry)
    {
        if (!cfCountry.empty())   // Cloudflare's header proves the proxy, whatever hostname it was asked for
            return claim == "direct" || claim == "fallback" ? "fallback" : "proxied";
        if (host.rfind("ws.", 0) == 0)
            return "direct";
        return claim == "direct" || claim == "proxied" || claim == "fallback" ? claim : std::string();
    }

    // a MATCH line's seat list (bots=1,5,7: 0-based seats) as one flag per seat; a number out of range or not a number is left out
    inline std::vector<bool> seatList(const std::string &s, int players)
    {
        std::vector<bool> out(static_cast<size_t>(std::max(players, 0)), false);
        size_t at = 0;
        while (at <= s.size())
        {
            const size_t comma = std::min(s.find(',', at), s.size());
            const std::string item = s.substr(at, comma - at);
            if (!item.empty() && item.size() <= 2 && std::all_of(item.begin(), item.end(), [](char c) { return c >= '0' && c <= '9'; }))
            {
                const int k = std::atoi(item.c_str());
                if (k < players)
                    out[static_cast<size_t>(k)] = true;
            }
            at = comma + 1;
        }
        return out;
    }

    // a HELLO's wire level (its key=values): 0 when it says none or something that is not a level (a build from before levels)
    inline int wireOf(const std::map<std::string, std::string> &kv)
    {
        const auto it = kv.find("wire");
        if (it == kv.end() || it->second.empty() || it->second.size() > 4)
            return 0;
        if (it->second.find_first_not_of("0123456789") != std::string::npos)
            return 0;
        return std::stoi(it->second);
    }

    // player name: letters, digits, '_' and '-', up to 16
    inline std::string cleanName(const std::string &s)
    {
        std::string out;
        for (char c : s)
            if ((std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') && out.size() < 16u)
                out += c;
        return out;
    }

    // well-formed UTF-8 (a browser closes a WebSocket that carries a text frame that isn't)
    inline bool validUtf8(const std::string &s)
    {
        size_t i = 0;
        while (i < s.size())
        {
            const unsigned char b = static_cast<unsigned char>(s[i]);
            const size_t more = b < 0x80 ? 0 : b >= 0xC2 && b <= 0xDF ? 1 : b >= 0xE0 && b <= 0xEF ? 2 : b >= 0xF0 && b <= 0xF4 ? 3 : SIZE_MAX;
            if (more == SIZE_MAX || i + more >= s.size())
                return false;
            for (size_t k = 1; k <= more; ++k)
                if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80)
                    return false;
            if (b == 0xE0 && static_cast<unsigned char>(s[i + 1]) < 0xA0 || b == 0xED && static_cast<unsigned char>(s[i + 1]) > 0x9F ||
                b == 0xF0 && static_cast<unsigned char>(s[i + 1]) < 0x90 || b == 0xF4 && static_cast<unsigned char>(s[i + 1]) > 0x8F)
                return false;
            i += more + 1;
        }
        return true;
    }

    // A lobby member's monster: "<monster>" or "<monster>:<skin id>" (a mod skin, mods/<mod>/skins/<id>/: a-z, 0-9 and _, up to 32,
    // not starting with a digit, as WOTM_MATCH reads them). In the MATCH line it is what WOTM_MATCH reads
    struct Pick
    {
        int monster = 0;
        std::string skin;
        std::string text() const { return std::to_string(monster) + (skin.empty() ? "" : ":" + skin); }
    };
    inline bool parsePick(const std::string &s, Pick &out)
    {
        const size_t colon = s.find(':');
        const std::string num = s.substr(0, colon);
        if (num.empty() || num.size() > 3 || num.find_first_not_of("0123456789") != std::string::npos)
            return false;
        out.monster = std::atoi(num.c_str());
        out.skin = colon == std::string::npos ? "" : s.substr(colon + 1);
        // a skin id that starts with a digit would reach WOTM_MATCH as a disc costume number (past the lobby's costume check)
        if (colon != std::string::npos &&
            (out.skin.empty() || out.skin.size() > 32u || (out.skin[0] >= '0' && out.skin[0] <= '9') ||
             out.skin.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos))
            return false;
        return true;
    }

    // A lobby stage: a stock stage number, or a saved map's id (mods/<mod>/stages/<id>/: a letter, then a-z, 0-9 and _, up to 16)
    inline bool validStage(const std::string &s)
    {
        if (!s.empty() && s.size() <= 3u && s.find_first_not_of("0123456789") == std::string::npos)
            return true;
        return !s.empty() && s.size() <= 16u && s[0] >= 'a' && s[0] <= 'z' &&
               s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
    }
}
