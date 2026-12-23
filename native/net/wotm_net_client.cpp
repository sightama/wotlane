// ABOUTME: Network match client implementation: a thread that joins with the token over the match transport (ENet or WebSocket),
// ABOUTME: relays inputs with acks and redundancy, applies drops and stops on desync. The game only calls pushSample/waitFrame/input.
#include "wotm_net_client.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace wotm_net
{
    MatchClient::~MatchClient() { stop(); }

    bool MatchClient::start(const ClientConfig &c, std::string &err)
    {
        stop();
        cfg_ = c;
        net_ = makeTransport(c.host);
        if (!net_->open(c.host, c.port, err))
        {
            net_.reset();
            return false;
        }
        connected_ = false;
        haveServerRtt_ = false;   // the last connection's round trip says nothing about this one
        held_.clear();            // the last connection's held packets are no input of this match
        const std::string where = isWebSocketAddress(c.host) ? c.host : c.host + ":" + std::to_string(c.port);
        {
            std::lock_guard<std::mutex> lk(mu_);
            status_ = Status::Connecting;
            message_ = "connecting to " + where;
            local_ = -1;
            watching_ = false;
            controlQueue_.clear();
            sceneQueue_.clear();
            sceneSeats_ = 0;
            sceneIn_ = {};
            sceneZip_.reset();
            scene_.clear(), sceneFresh_ = false, sceneStats_ = {};
            snapshotAsked_ = snapshotFrame_ = takeover_ = kNoFrame;
            snapshotTotal_ = 0;
            snapshotRecvBytes_ = 0;
            resetSnapshot();
            snapshotRefusal_.clear();
        }
        unpackingActive_ = false, unpacking_.clear();
        stop_ = false;
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void MatchClient::stop()
    {
        if (thread_.joinable())
        {
            stop_ = true;
            thread_.join();
        }
        if (net_)
        {
            net_->close();
            net_.reset();
        }
        connected_ = false;
        std::lock_guard<std::mutex> lk(mu_);
        if (status_ == Status::Connecting || status_ == Status::Waiting || status_ == Status::Running)
            status_ = Status::Idle;
        cv_.notify_all();
    }

    void MatchClient::setStatus(Status s, const std::string &msg)
    {
        status_ = s;
        message_ = msg;
        cv_.notify_all();
    }

    void MatchClient::run()
    {
        const std::string where = isWebSocketAddress(cfg_.host) ? cfg_.host : cfg_.host + ":" + std::to_string(cfg_.port);
        while (!stop_)
        {
            if (cfg_.stallOnRepair && repairAt() != kNoFrame)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            TransportEvent ev;
            int wait = unpackingActive_ ? 0 : 1;   // a state being unpacked goes on at once
            while (net_->poll(ev, wait))
            {
                wait = 0;
                if (ev.kind == TransportEvent::Kind::Connected)
                {
                    connected_ = true;
                    proto::Join j;
                    j.token = cfg_.token, j.buildId = cfg_.buildId, j.configHash = cfg_.configHash, j.name = cfg_.name;
                    net_->send(proto::kControl, proto::encode(j), true);
                }
                else if (ev.kind == TransportEvent::Kind::Message)
                    handle(ev.data);
                else
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (status_ == Status::Connecting)
                        setStatus(Status::Lost, "no answer from the server " + where);
                    else if (status_ != Status::Rejected && status_ != Status::Desynced)
                        setStatus(Status::Lost, "connection to the server dropped");
                    connected_ = false;
                }
            }
            if (connected_)
            {
                rtt_ = haveServerRtt_ ? serverRtt_.load() : net_->rttMs();
                sendInput(Clock::now());
            }
            stepUnpack();
        }
    }

    // On the network thread, between its polls: the state whose parts are all in is unpacked a step (kUnpackStepBytes) at a time, outside
    // mu_, so neither the game's calls nor the network loop wait on it long. A stream statezip refuses is delivered empty, which the
    // game's decode refuses as it does a bad raw state (the reason in snapshotRefusal)
    void MatchClient::stepUnpack()
    {
        if (!unpackingActive_)
        {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (!snapshotPackedReady_)
                    return;
                unpacking_ = std::move(snapshotPacked_);
                snapshotPacked_.clear(), snapshotPackedReady_ = false;
                unpackingGen_ = snapshotGen_;
            }
            unpackingActive_ = true;
            std::string why;
            if (!unpacker_.start(unpacking_.data(), unpacking_.size(), proto::kMaxSnapshot, why))
                return finishUnpack({}, why);
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (unpackingGen_ != snapshotGen_)   // started over meanwhile (another donor, a repair): no use finishing this one
            {
                unpackingActive_ = false;
                unpacking_.clear(), unpacking_.shrink_to_fit();
                return;
            }
        }
        switch (unpacker_.step(kUnpackStepBytes))
        {
        case statezip::Unpacker::Step::More:
            return;
        case statezip::Unpacker::Step::Done:
            return finishUnpack(unpacker_.take(), {});
        case statezip::Unpacker::Step::Failed:
            return finishUnpack({}, unpacker_.why());
        }
    }

    void MatchClient::finishUnpack(std::vector<uint8_t> raw, const std::string &why)
    {
        unpackingActive_ = false;
        unpacking_.clear(), unpacking_.shrink_to_fit();
        std::lock_guard<std::mutex> lk(mu_);
        if (unpackingGen_ != snapshotGen_)   // the state started over meanwhile (another donor, a repair): this one is dropped
            return;
        snapshot_ = std::move(raw);
        snapshotRefusal_ = why;
        snapshotDone_ = true;
        cv_.notify_all();
    }

    void MatchClient::resetSnapshot()
    {
        snapshot_.clear();
        snapshotFrame_ = kNoFrame, snapshotTotal_ = 0;
        snapshotDone_ = false;
        snapshotPacked_.clear(), snapshotPackedReady_ = false;
        ++snapshotGen_;
    }

    void MatchClient::handle(const std::vector<uint8_t> &data)
    {
        std::lock_guard<std::mutex> lk(mu_);
        switch (proto::typeOf(data))
        {
        case proto::Type::Welcome:
        {
            proto::Welcome w;
            if (!proto::decode(data, w))
                break;
            // a spectator gets no seat and takes no seat; a player's Welcome must name one (the server never mixes them up: this
            // refusal is the protocol error it would be)
            if ((w.player == proto::kWatcherSlot) != cfg_.watch)
            {
                setStatus(Status::Rejected, cfg_.watch ? "rejected: the server gave this watcher a seat" : "rejected: the server gave this player no seat");
                break;
            }
            watching_ = cfg_.watch;
            local_ = watching_ ? -1 : w.player;
            if (cfg_.wire >= proto::kWireWideSeats)   // (an older server ignores it)
                controlQueue_.push_back(proto::encode(proto::WireLevel{static_cast<uint8_t>(cfg_.wire)}));
            players_ = w.players;
            setStatus(Status::Waiting, watching_ ? "waiting for the fight" : "waiting for the other players");
            break;
        }
        case proto::Type::Reject:
        {
            proto::Reject r;
            proto::decode(data, r);
            setStatus(Status::Rejected, "rejected by the server: " + r.reason);
            break;
        }
        case proto::Type::Start:
        {
            proto::Start s;
            if (proto::decode(data, s) && (local_ >= 0 || watching_))
            {
                schedule_ = LocalSchedule(s.delay);
                names_ = s.names;
                inputs_ = InputTimeline(players_, s.delay, cfg_.bots);
                for (const auto &d : drops_)
                    inputs_.drop(d.first, d.second);
                serverAck_ = s.delay;
                proposed_.clear();
                proposedNext_ = s.delay;
                sentAcks_.assign(static_cast<size_t>(players_), 0u);
                setStatus(Status::Running, "match in progress");
            }
            break;
        }
        case proto::Type::Inputs:
        {
            proto::Inputs in;
            if (status_ != Status::Running || !proto::decode(data, in))
                break;
            serverAck_ = std::max(serverAck_, in.ackOwn);
            bool changed = false;
            for (const proto::InputRun &r : in.runs)
                for (size_t k = 0; k < r.states.size(); ++k)
                {
                    const uint32_t f = r.first + static_cast<uint32_t>(k);
                    if (!inputs_.has(r.player, f))
                        inputs_.set(r.player, f, r.states[k]), changed = true;
                }
            if (cfg_.clock && local_ >= 0)   // proposals the server has received and sealed are no longer needed, to send or to predict
                proposed_.erase(proposed_.begin(), proposed_.lower_bound(std::min(serverAck_, inputs_.nextMissing(local_))));
            if (changed)
            {
                dirty_ = true;   // acknowledge what arrived
                cv_.notify_all();
            }
            else if (!in.runs.empty())
                dirty_ = true;   // a resend: the previous ack was lost
            break;
        }
        case proto::Type::Drop:
        {
            proto::Drop d;
            if (proto::decode(data, d))
            {
                drops_.push_back({d.player, d.frame});
                if (status_ == Status::Running)
                    inputs_.drop(d.player, d.frame);
                cv_.notify_all();
            }
            break;
        }
        case proto::Type::Away:
        {
            proto::Away a;
            if (proto::decode(data, a))
            {
                if (away_.size() <= a.player)
                    away_.resize(a.player + 1u, false);
                away_[a.player] = a.away;
            }
            break;
        }
        case proto::Type::Pace:
        {
            proto::Pace p;
            if (proto::decode(data, p) && status_ == Status::Running)
                schedule_.setTarget(p.delay);
            break;
        }
        case proto::Type::Rtt:
        {
            proto::Rtt r;
            if (proto::decode(data, r))
                serverRtt_ = r.ms, haveServerRtt_ = true;
            break;
        }
        case proto::Type::SnapshotAsk:
        {
            proto::SnapshotAsk a;
            if (proto::decode(data, a))
                snapshotAsked_ = a.frame;
            break;
        }
        case proto::Type::SnapshotPart:
        {
            proto::SnapshotPart p;
            if (!(cfg_.lateJoin || cfg_.watch || repair_ != kNoFrame || promoteStatePending_) || snapshotDone_ || !proto::decode(data, p))
                break;
            if (p.offset == 0 || p.frame != snapshotFrame_)   // a new transfer (another donor): start over
            {
                resetSnapshot();
                snapshotFrame_ = p.frame, snapshotTotal_ = p.total;
            }
            if (p.offset != snapshot_.size() || p.total != snapshotTotal_)
                break;
            snapshot_.insert(snapshot_.end(), p.data.begin(), p.data.end());
            snapshotRecvBytes_ += p.data.size();
            if (snapshot_.size() == snapshotTotal_)   // all in: packed (statezip), the network thread unpacks it (stepUnpack)
            {
                snapshotPacked_ = std::move(snapshot_);
                snapshot_.clear();
                snapshotPackedReady_ = true;
            }
            break;
        }
        case proto::Type::Repair:   // its state differed from the copy's: the copy's state follows, to load as a joiner's
        {
            proto::Repair r;
            if (proto::decode(data, r))
            {
                repair_ = r.frame;
                repairPending_ = true;
                resetSnapshot();
                cv_.notify_all();
            }
            break;
        }
        case proto::Type::ThinStart:   // a thin player joining a fight in progress: its inputs start here (it took no state)
        {
            proto::ThinStart t;
            if (cfg_.lateJoin && proto::decode(data, t))
            {
                inputs_.startAt(t.frame);
                cv_.notify_all();
            }
            break;
        }
        case proto::Type::Demote:   // its game fell behind the clock: its seat is a thin player's from this frame until a Promote
        {
            proto::Demote d;
            if (proto::decode(data, d))
                demoted_ = d.frame, demotedForGood_ = d.stays != 0;
            break;
        }
        case proto::Type::Step:   // (#124) the match drops to the game's 30 Hz mode from this frame: the server holds the inputs back until told
        {
            proto::Step st;
            if (cfg_.wire >= proto::kWireStepSwitch && proto::decode(data, st))   // (a game below it cannot switch: it says nothing)
            {
                stepFrom_ = st.frame, stepTo_ = st.step;
                if (cfg_.sayStepSeen)
                    controlQueue_.push_back(proto::encode(proto::StepSeen{st.frame}));
            }
            break;
        }
        case proto::Type::SceneSeats:
        {
            proto::SceneSeats s;
            if (proto::decode(data, s))
                sceneSeats_ = s.seats;
            break;
        }
        case proto::Type::ScenePart:
        {
            proto::ScenePart p;
            std::vector<uint8_t> packed, raw;
            uint32_t frame = 0;
            if (!proto::decode(data, p))
                break;
            sceneStats_.wireBytes += p.data.size();
            if (sceneIn_.add(p) && sceneIn_.take(frame, packed))
            {
                if (!sceneZip_.unpack(frame, packed, raw))
                {
                    ++sceneStats_.refused;
                    break;
                }
                scene_ = std::move(raw), sceneFrame_ = frame, sceneSeat_ = p.seat, sceneFresh_ = true;
                ++sceneStats_.frames;
            }
            break;
        }
        case proto::Type::Takeover:
        {
            proto::Takeover t;
            if (!cfg_.lateJoin || watching_ || !proto::decode(data, t))
                break;
            takeover_ = t.frame;
            schedule_.startAt(t.frame);
            serverAck_ = std::max(serverAck_, t.frame);
            proposedNext_ = std::max(proposedNext_, t.frame);
            break;
        }
        case proto::Type::Desync:
        {
            proto::Desync d;
            if (proto::decode(data, d))
            {
                desyncFrame_ = d.frame;
                setStatus(Status::Desynced, "desync: " + d.detail);
            }
            break;
        }
        default:
            break;
        }
    }

    // sends the local inputs the server hasn't acknowledged and the acks for what has arrived: as soon as there is something new, and
    // every 16 ms while the server is behind
    void MatchClient::sendInput(Clock::time_point now)
    {
        std::vector<uint8_t> packet;
        std::vector<proto::Away> aways;
        std::vector<proto::Hash> hashes;
        std::vector<proto::Window> windows;
        std::vector<std::vector<uint8_t>> controls, scene;
        {
            std::lock_guard<std::mutex> lk(mu_);
            hashes.swap(hashQueue_);
            aways.swap(awayQueue_);
            windows.swap(windowQueue_);
            controls.swap(controlQueue_);
            if (net_->drained())   // the frames of drawing before have left: no queue of them builds up behind a slow server
            {
                for (auto &seat : sceneQueue_)
                    scene.insert(scene.end(), std::make_move_iterator(seat.second.begin()), std::make_move_iterator(seat.second.end()));
                sceneQueue_.clear();
            }
            if (status_ == Status::Running && (local_ >= 0 || watching_))
            {
                // a late joiner's seat is the bot's until its takeover frame: nothing of its own goes out before; a spectator has no
                // seat and sends its acks alone
                const bool own = !watching_ && (!cfg_.lateJoin || takeover_ != kNoFrame);
                const uint32_t have = !own ? serverAck_ : cfg_.clock ? proposedNext_ : inputs_.nextMissing(local_);
                std::vector<uint32_t> acks(static_cast<size_t>(players_));
                for (int q = 0; q < players_; ++q)
                    acks[static_cast<size_t>(q)] = inputs_.nextMissing(q);
                const bool pending = serverAck_ < have;
                if (dirty_ || acks != sentAcks_ || (pending && now - lastSend_ > std::chrono::milliseconds(16)))
                {
                    proto::Input m;
                    m.acks = acks;
                    m.own.player = static_cast<uint8_t>(std::max(local_, 0));
                    m.own.first = serverAck_;
                    const uint32_t to = std::min(have, serverAck_ + static_cast<uint32_t>(proto::kMaxRun));
                    for (uint32_t f = serverAck_; f < to; ++f)
                    {
                        const auto it = proposed_.find(f);
                        m.own.states.push_back(!cfg_.clock ? inputs_.get(local_, f) : it != proposed_.end() ? it->second : PadState{});
                    }
                    packet = proto::encode(m);
                    sentAcks_ = acks;
                    dirty_ = false;
                    lastSend_ = now;
                }
            }
        }
        // a promotion goes before the hashes it makes count (a thin seat's are dropped: one sent first would be lost to the room)
        for (const std::vector<uint8_t> &c : controls)
            if (proto::typeOf(c) == proto::Type::Promote)
                net_->send(proto::kControl, c, true);
        for (const proto::Hash &h : hashes)
        {
            net_->send(proto::kControl, proto::encode(h), true);
        }
        for (const proto::Away &a : aways)
            net_->send(proto::kControl, proto::encode(a), true);
        for (const proto::Window &w : windows)
            net_->send(proto::kControl, proto::encode(w), true);
        for (const std::vector<uint8_t> &c : controls)
            if (proto::typeOf(c) != proto::Type::Promote)
                net_->send(proto::kControl, c, true);
        for (const std::vector<uint8_t> &c : scene)
            net_->send(proto::kControl, c, true);
        if (!packet.empty() && !(cfg_.dropInputPercent > 0 && static_cast<int>(rng_() % 100u) < cfg_.dropInputPercent))
        {
            if (cfg_.sendDelayMs > 0)
                held_.push_back({now + std::chrono::milliseconds(cfg_.sendDelayMs), std::move(packet)});
            else
                net_->send(proto::kInputs, packet, false);
        }
        while (!held_.empty() && held_.front().first <= now)
        {
            net_->send(proto::kInputs, held_.front().second, false);
            held_.pop_front();
        }
    }

    MatchClient::Status MatchClient::status() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return status_;
    }

    std::string MatchClient::message() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return message_;
    }

    bool MatchClient::waitStarted(int ms)
    {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, std::chrono::milliseconds(ms),
                     [&] { return status_ != Status::Connecting && status_ != Status::Waiting; });
        return status_ == Status::Running;
    }

    int MatchClient::localPlayer() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return local_;
    }

    bool MatchClient::watching() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return watching_;
    }

    int MatchClient::players() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return players_;
    }

    uint32_t MatchClient::newestFrame() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        uint32_t newest = 0;
        for (int q = 0; q < players_; ++q)
            newest = std::max(newest, inputs_.nextMissing(q));
        return newest;
    }

    uint32_t MatchClient::delay() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return schedule_.delay();
    }

    uint32_t MatchClient::delayTarget() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return schedule_.target();
    }

    std::vector<std::string> MatchClient::names() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return names_;
    }

    void MatchClient::pushLocal(uint32_t frame, const PadState &s)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (status_ != Status::Running || local_ < 0)
            return;
        if (cfg_.clock)
        {
            if (frame != proposedNext_)   // proposals are one stream, frame after frame (the server takes no gap)
                return;
            proposed_[frame] = s, ++proposedNext_;
        }
        else
            inputs_.set(local_, frame, s);
        dirty_ = true;
    }

    bool MatchClient::sampleDue() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (status_ != Status::Running || local_ < 0 || watching_ || !cfg_.clock || (cfg_.lateJoin && takeover_ == kNoFrame))
            return false;
        return proposedNext_ <= inputs_.firstMissing() + schedule_.delay();
    }

    uint32_t MatchClient::pushSample(const PadState &s, std::vector<std::pair<uint32_t, PadState>> *filled)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (filled)
            filled->clear();
        if (status_ != Status::Running || local_ < 0 || watching_ || (cfg_.lateJoin && takeover_ == kNoFrame))
            return kNoFrame;
        const auto fills = schedule_.push(s);
        if (filled)
            *filled = fills;
        if (cfg_.thin && inputs_.firstMissing() > 256u)   // no game waits for a frame here: the inputs a frame long gone held go now
            inputs_.discardBefore(inputs_.firstMissing() - 256u);
        for (const auto &f : fills)
        {
            if (cfg_.clock)   // a proposal: the server seals the frame it lands on
                proposed_[f.first] = f.second, proposedNext_ = std::max(proposedNext_, f.first + 1u);
            else
                inputs_.set(local_, f.first, f.second);
        }
        dirty_ = true;
        return fills.empty() ? kNoFrame : fills.back().first;   // a grow step puts a repeat first, then this sample
    }

    bool MatchClient::waitFrame(uint32_t frame, int ms)
    {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return status_ != Status::Running || inputs_.ready(frame); });
        const bool ok = status_ == Status::Running && inputs_.ready(frame);
        if (ok && frame > 256u && !repairPending_ && !promoteStatePending_)
            inputs_.discardBefore(frame - 256u);
        return ok;
    }

    PadState MatchClient::input(int player, uint32_t frame) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return inputs_.get(player, frame);
    }

    std::vector<int> MatchClient::missing(uint32_t frame) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<int> out;
        for (int q = 0; q < players_; ++q)
            if (!inputs_.has(q, frame))
                out.push_back(q);
        return out;
    }

    bool MatchClient::arrived(int player, uint32_t frame, PadState &s) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!inputs_.has(player, frame))
            return false;
        s = inputs_.get(player, frame);
        return true;
    }

    PadState MatchClient::prediction(int player) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        const uint32_t next = inputs_.nextMissing(player);
        return next == 0u ? PadState{} : inputs_.get(player, next - 1u);
    }

    PadState MatchClient::prediction(int player, uint32_t frame) const
    {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (cfg_.clock && player == local_ && local_ >= 0)
            {
                const auto it = proposed_.upper_bound(frame);   // what it proposed for the frame (or the newest proposal before it)
                if (it != proposed_.begin())
                    return std::prev(it)->second;
            }
        }
        return prediction(player);
    }

    uint32_t MatchClient::firstMissing() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return inputs_.firstMissing();
    }

    uint32_t MatchClient::acked() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return serverAck_;
    }

    void MatchClient::setBudget(uint32_t frames)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (frames == budget_)
            return;
        budget_ = frames;
        windowQueue_.push_back({static_cast<uint8_t>(std::min(frames, 255u))});
    }

    void MatchClient::setAway(bool away)
    {
        std::lock_guard<std::mutex> lk(mu_);
        awayQueue_.push_back({0, away});
    }

    bool MatchClient::away(int player) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return player >= 0 && static_cast<size_t>(player) < away_.size() && away_[static_cast<size_t>(player)];
    }

    std::string MatchClient::waitingText(uint32_t frame) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (cfg_.clock)   // nobody waits for a player on the server clock: a missing frame is the server's (or the way to it)
            return inputs_.ready(frame) ? std::string() : std::string("Waiting for the server");
        std::string s;
        for (int q = 0; q < players_; ++q)
        {
            if (inputs_.has(q, frame))
                continue;
            s += s.empty() ? "Waiting for " : ", ";
            s += q < static_cast<int>(names_.size()) ? names_[static_cast<size_t>(q)] : "player " + std::to_string(q + 1);
            if (static_cast<size_t>(q) < away_.size() && away_[static_cast<size_t>(q)])
                s += " (their game tab is in the background)";
        }
        return s;
    }

    void MatchClient::sendHash(uint32_t frame, uint64_t hash, std::vector<uint64_t> blocks)
    {
        std::lock_guard<std::mutex> lk(mu_);
        hashQueue_.push_back({frame, hash, std::move(blocks)});
    }

    void MatchClient::sendScore(uint32_t frame, const std::vector<uint16_t> &kills, const std::vector<uint16_t> &deaths)
    {
        std::lock_guard<std::mutex> lk(mu_);
        controlQueue_.push_back(proto::encode(proto::Score{frame, kills, deaths}));
    }

    void MatchClient::sendScene(uint32_t frame, const std::vector<uint8_t> &bytes, uint8_t seat)
    {
        std::vector<std::vector<uint8_t>> parts;
        if (bytes.size() <= proto::kMaxScene)
            for (const proto::ScenePart &p : proto::splitScene(frame, bytes, seat))
                parts.push_back(proto::encode(p));
        std::lock_guard<std::mutex> lk(mu_);
        sceneQueue_[seat] = std::move(parts);
    }

    uint32_t MatchClient::sceneSeats() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return sceneSeats_;
    }

    void MatchClient::sendSceneSeat(uint8_t seat)
    {
        std::lock_guard<std::mutex> lk(mu_);
        controlQueue_.push_back(proto::encode(proto::SceneSeat{seat}));
    }

    bool MatchClient::takeScene(uint32_t &frame, std::vector<uint8_t> &bytes, uint8_t *seat)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!sceneFresh_)
            return false;
        frame = sceneFrame_, bytes = scene_, sceneFresh_ = false;
        if (seat)
            *seat = sceneSeat_;
        return true;
    }

    MatchClient::SceneStats MatchClient::sceneStats() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return sceneStats_;
    }

    bool MatchClient::waitAcked(int ms)
    {
        const auto until = Clock::now() + std::chrono::milliseconds(ms);
        for (;;)
        {
            {
                std::lock_guard<std::mutex> lk(mu_);
                // what this player sent the server: its proposals on the clock, else its inputs
                const uint32_t own = cfg_.clock ? proposedNext_ : inputs_.nextMissing(local_);
                if (status_ == Status::Running && (watching_ || serverAck_ >= own))
                    return true;
            }
            if (Clock::now() >= until)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    uint32_t MatchClient::snapshotAsked() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return snapshotAsked_;
    }

    // packed here (statezip), on the caller's thread (the game's encoder thread, never its game thread), before mu_ is taken
    void MatchClient::sendSnapshot(uint32_t frame, const std::vector<uint8_t> &raw)
    {
        // WOTM_NET_SAVESTATE=<folder>: each state sent, as the game gave it, to <folder>/state_<frame>.raw (measuring the drop-in state)
        static const char *const saveTo = std::getenv("WOTM_NET_SAVESTATE");
        if (saveTo && *saveTo)
            if (FILE *f = std::fopen((std::string(saveTo) + "/state_" + std::to_string(frame) + ".raw").c_str(), "wb"))
                std::fwrite(raw.data(), 1, raw.size(), f), std::fclose(f);
        const std::vector<uint8_t> state = statezip::pack(raw);
        std::lock_guard<std::mutex> lk(mu_);
        snapshotAsked_ = kNoFrame;
        const uint32_t total = static_cast<uint32_t>(std::min<size_t>(state.size(), proto::kMaxSnapshot));
        uint32_t at = 0;
        do   // an empty state is still one part, so the joiner hears it is complete
        {
            proto::SnapshotPart p;
            p.frame = frame, p.total = total, p.offset = at;
            p.data.assign(state.begin() + at, state.begin() + std::min(total, at + proto::kSnapshotPartBytes));
            controlQueue_.push_back(proto::encode(p));
            at += proto::kSnapshotPartBytes;
        } while (at < total);
    }

    bool MatchClient::snapshot(std::vector<uint8_t> &state, uint32_t &frame) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!snapshotDone_)
            return false;
        state = snapshot_;
        frame = snapshotFrame_;
        return true;
    }

    std::string MatchClient::snapshotRefusal() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return snapshotRefusal_;
    }

    uint64_t MatchClient::snapshotBytesReceived() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return snapshotRecvBytes_;
    }

    void MatchClient::restored(uint32_t frame)
    {
        std::lock_guard<std::mutex> lk(mu_);
        promoteStatePending_ = false;
        inputs_.startAt(frame);
        cv_.notify_all();
    }

    void MatchClient::ready(uint32_t frame)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (watching_)   // a spectator takes no seat: nothing to be ready for
            return;
        controlQueue_.push_back(proto::encode(proto::Ready{frame}));
    }

    uint32_t MatchClient::stepFrom(uint8_t &step) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        step = stepTo_;
        return stepFrom_;
    }

    uint32_t MatchClient::demotedAt() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return demoted_;
    }

    bool MatchClient::demotedForGood() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return demotedForGood_;
    }

    void MatchClient::promote(uint32_t frame)
    {
        std::lock_guard<std::mutex> lk(mu_);
        controlQueue_.push_back(proto::encode(proto::Promote{frame}));
    }

    void MatchClient::requestPromoteState()
    {
        std::lock_guard<std::mutex> lk(mu_);
        resetSnapshot();
        promoteStatePending_ = true;
        controlQueue_.push_back(proto::encode(proto::Promote{kNoFrame}));
    }

    void MatchClient::setThin(bool thin)
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_.thin = thin;
    }

    uint32_t MatchClient::repairAt() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return repair_;
    }

    void MatchClient::repaired(uint32_t frame)
    {
        std::lock_guard<std::mutex> lk(mu_);
        repairPending_ = false;
        controlQueue_.push_back(proto::encode(proto::Repaired{frame}));
    }

    void MatchClient::cancelRepair()
    {
        std::lock_guard<std::mutex> lk(mu_);
        repairPending_ = false;
        promoteStatePending_ = false;
    }

    bool MatchClient::inputsKeptFrom(uint32_t frame) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return frame >= inputs_.keptFrom();
    }

    uint32_t MatchClient::takeoverFrame() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return takeover_;
    }

    uint32_t MatchClient::dropFrame(int player) const
    {
        std::lock_guard<std::mutex> lk(mu_);
        uint32_t f = 0xFFFFFFFFu;
        for (const auto &d : drops_)
            if (d.first == player)
                f = std::min(f, d.second);
        return f;
    }

    uint32_t MatchClient::desyncFrame() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return desyncFrame_;
    }
}
