// ABOUTME: Mid-fight drop-in in the game (a world fight, MATCH bots=): every member keeps its first frame's hashes and sends its state when
// ABOUTME: the server asks; a late joiner (WOTM_NETJOIN=1) restores the state it gets, runs the frames since unpaced, then says ready.
//
// The server side and the messages are in docs/ONLINE.md ("The global world"); the encoding in native/wotm_dropin.hpp. The state is the
// rollback snapshot (wotm_rollback.inc, its pieces), saved and restored at rtMain's frame boundary, right before wotm_sync::frame.
//   The first frame: two PCs that booted the same fight hold the same state at its first fight-loop boundary while every input so far is
//   one of the neutral frames before the fight's starting delay. There a member keeps the hashes of that state (the base of what it
//   sends) and a joiner keeps the whole state (the base it rebuilds on); the joiner gets there without anyone's inputs and waits there
//   for the room's state.
//   A member asked for the state (MatchClient::snapshotAsked) saves it at the boundary of the frame asked and encodes and sends it on
//   another thread. With WOTM_ROLLBACK that boundary may run on predicted inputs: the state is kept there (again at every redo that
//   passes the frame) and sent once the frame is final (wotm::dropin::DonorAnswer), so every donor's state is of the same point of
//   the same history whether it runs rollback or not.
//   A joiner restores it and runs the frames since without the pacing wait, the drawing capture or sound output, its seat still the
//   bot's; near the newest frame its inputs allow it says ready, and its seat becomes its own at the takeover frame the server picks.
//   One that falls further behind for kGiveUpSec gives up (the page tries again later).
//   A spectator (WOTM_NETWATCH=1, docs/ONLINE.md "Watching a fight") takes the same road into a fight in progress (MATCH join=1 too) and
//   then watches instead of taking a seat: paced, drawn and heard, every seat's inputs the room's and none of its own; one that falls
//   kWatchBehind frames behind catches up again unpaced. From the first frame (no join=1) it needs no state at all.
//   The server's own copy of the fight (WOTM_NETSIM=1 with WOTM_NETWATCH=1, headless; docs/investigacoes/2026-12-05/server-sim) is a
//   spectator from the first frame that plays the member's part otherwise: it keeps the first frame's hashes and sends its state when
//   asked (the server asks it first; it keeps the whole first frame too and sends the state XORed with it, wotm_dropin.hpp), and it
//   reports every seat's kills and deaths from the fight book whenever they change (Score).
namespace wotm_dropin
{
    namespace rb = wotm::rollback;
    using clk = std::chrono::steady_clock;

    enum class Phase
    {
        Off,          // not a drop-in fight
        FirstFrame,   // before the first frame's state is kept
        Waiting,      // a joiner at its first frame, waiting for the room's state
        CatchingUp,   // a joiner running the frames since the state, unpaced
        Holding,      // a stream-first joiner holding at the sealed frames for 2 s before promoting
        Ready,        // a joiner that said ready, waiting for its takeover frame
        Playing,      // a member (a joiner from its takeover frame on)
        Watching,     // a spectator, paced to the newest frame its inputs allow
    };
    Phase g_phase = Phase::Off;
    bool g_joiner = false;
    bool g_streamFirst = false;   // MATCH join=1 thin=1 promote=1 (WOTM_STREAMFIRST=1): draws copy stream while catching up, then promotes
    bool g_demoted = false;       // currently catching up hidden after a server Demote (re-promotes unless demotedForGood)
    bool g_musicHeld = false;     // a stream-first joiner: the stage's music downloads once it plays or stays on the stream (releaseMusic)
    bool g_repairCapable = false; // WOTM_REPAIR=1 member: keeps compressed first frame and loads copy state on proto::Repair
    bool g_repairing = false;     // currently catching up unpaced after restoring the copy's repair state
    uint32_t g_repairStateFrame = 0;
    bool g_watcher = false;
    bool g_referee = false;   // the server's own copy of the fight (WOTM_NETSIM=1): a spectator that donates and reports the score
    constexpr uint32_t kWatchBehind = 90;   // a spectator this many frames behind the newest input catches up unpaced again
    uint32_t g_firstFrameMax = 0;            // the fight's starting delay: the frames before it are neutral for everyone
    wotm::dropin::Baseline g_baseline;       // a member's: the first frame's hashes
    rb::Snapshot g_firstFrame;               // a joiner's: the whole first frame, until it rebuilt the room's state on it
    rb::Snapshot g_donorFirst;               // the server's copy's: the whole first frame, to send its states XORed with it
    // a member's state on its way out; joined when the program ends (a finished thread never joined would end it with std::terminate),
    // while the baseline and the network it uses still exist (both are defined before it)
    struct Encoder
    {
        std::thread thread;
        std::atomic<bool> busy{false};   // the thread is encoding or sending (a join then would wait on it)
        ~Encoder()
        {
            if (thread.joinable())
                thread.join();
        }
    } g_encoder;
    static_assert(wotm::dropin::kNoFrame == wotm_net::MatchClient::kNoFrame);
    wotm::dropin::DonorAnswer g_answer;      // a member's: what to do about the server's ask at each boundary
    struct Saved                             // the live state of a boundary, on its way to a joiner
    {
        std::shared_ptr<rb::Snapshot> state;
        double saveMs = 0.0;
    } g_kept;                                // with rollback: the asked frame's, until that frame is final
    Saved g_pending;                         // a state to send, until the encoder is free
    uint32_t g_lastAsk = wotm_net::MatchClient::kNoFrame;   // the ask g_kept is for
    clk::time_point g_restoredAt;
    clk::time_point g_firstFrameAt;
    clk::time_point g_holdingAt;
    wotm_net::PromoteWatch g_promoteWatch;
    wotm_net::PromoteRetry g_promoteRetry;
    wotm_net::MusicReleaseWatch g_musicWatch;   // when a promoted joiner's held music loads (level with the fight, or the cap)
    double g_musicLevelMs = wotm_net::MusicReleaseWatch::kLevelMs;   // WOTM_MUSIC_LEVEL_MS (tests: past the cap, the cap releases it)
    wotm_net::DemoteWatch g_demoteWatch;
    wotm_net::DemoteCatchUpGate g_demoteCatchUp;
    wotm_net::DemoteRetryWatch g_demoteRetry;
    wotm_net::RepairWatch g_repairWatch;
    wotm_net::CompressedSnapshot g_repairBase;   // zstd-packed first frame for mid-fight repair (WOTM_REPAIR=1)
    uint32_t g_restoredFrame = 0;
    constexpr uint32_t kReadyWithin = 6;     // a joiner this close to the newest frame its inputs allow says ready
    constexpr uint32_t kReadyAgain = 15;     // a joiner not seated yet says ready again every this many frames
    constexpr double kGiveUpSec = 15.0;      // a joiner whose gap to that frame hasn't shrunk in this long gives up
    struct GapMark { clk::time_point at; uint32_t gap = 0; } g_gapMark;
    bool g_selfTest = false;                 // WOTM_DROPIN_SELFTEST (selfTest, below)

    bool catchingUp() { return g_phase == Phase::CatchingUp; }
    bool holding() { return g_phase == Phase::Holding; }
    bool repairing() { return g_repairing; }
    bool streamingHidden() { return g_streamFirst || g_demoted; }

    void init()
    {
        if (const char *t = std::getenv("WOTM_DROPIN_SELFTEST"); t && std::atoi(t) > 0 && !wotm_sync::g_net && wotm_sync::g_fixedStep)
            g_selfTest = true;
        const char *bots = std::getenv("WOTM_NETBOTS"), *join = std::getenv("WOTM_NETJOIN"), *watch = std::getenv("WOTM_NETWATCH");
        g_watcher = wotm_sync::g_net && watch && std::strcmp(watch, "1") == 0;
        const char *sim = std::getenv("WOTM_NETSIM");
        g_referee = g_watcher && sim && std::strcmp(sim, "1") == 0;
        if (g_referee)
            std::fprintf(stderr, "[dropin] the server's copy of the fight: a spectator that donates the state and reports the score\n");
        if (!wotm_sync::g_net || !bots)   // empty in a world fight of 8 humans: drop-in all the same
            return;
        g_streamFirst = join && std::strcmp(join, "1") == 0 && wotmStreamFirst();
        g_joiner = join && std::strcmp(join, "1") == 0 && (!wotmThin() || g_streamFirst);   // a plain thin player joins with no state
        const char *rep = std::getenv("WOTM_REPAIR");
        g_repairCapable = rep && std::strcmp(rep, "1") == 0 && !g_watcher && !g_referee && (!wotmThin() || g_streamFirst);
        g_phase = Phase::FirstFrame;
        if (g_streamFirst)   // the line carries the copy's stream, then the catch-up after promotion; the music's samples only, never its place in the game
        {
            g_musicHeld = true;
            wotmSoundHoldMusic(true);
            g_musicWatch.sampleRtt(wotm_sync::g_net->rttMs());   // the line before the stream fills it
            if (const char *lv = std::getenv("WOTM_MUSIC_LEVEL_MS"); lv && *lv)
                g_musicLevelMs = std::max(0.0, std::atof(lv));
            std::fprintf(stderr, "[dropin] stream-first: the stage's music waits until it is level with the fight\n");
        }
        std::fprintf(stderr, "[dropin] on: %s%s (bots %s)\n",
                     g_referee ? "the server's copy" : g_watcher ? "watching" : g_streamFirst ? "joining on the stream first" : g_joiner ? "joining" : "a member",
                     g_joiner && !g_streamFirst ? " a fight in progress" : "", bots);
    }

    bool watching() { return g_watcher; }

    // at netStart: the fight's starting delay (a joiner gets the room's in its Start)
    void started(uint32_t delay) { g_firstFrameMax = delay; }

    double ms(clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

    // the live state of this boundary, into `k` (a snapshot saved before copies only the pages written since; an empty one all the RAM in use)
    void saveState(Saved &k, uint32_t frame)
    {
        const auto t0 = clk::now();
        if (!k.state)
            k.state = std::make_shared<rb::Snapshot>();
        wotm_rollback::g_state.save(*k.state, frame);
        k.saveMs = ms(t0, clk::now());
    }

    // a state the room wants: encoded and sent on another thread (one at a time). A sound stream travels as its place on the disc, never
    // as its samples (wotm::dropin::encode), so the state does not wait for this PC's loads of them. Checked at each boundary, never
    // waited for: in the browser this is the main thread, which must not block on an encoder
    void sendPending()
    {
        if (!g_pending.state || g_encoder.busy)
            return;
        if (g_encoder.thread.joinable())
            g_encoder.thread.join();
        g_encoder.busy = true;
        g_encoder.thread = std::thread([k = std::move(g_pending)] {
            const auto t1 = clk::now();
            // the copy holds the first frame and sends the state XORed with it (it packs far smaller); a member sends it plain
            const rb::Snapshot *first = g_donorFirst.ends.empty() ? nullptr : &g_donorFirst;
            const std::vector<uint8_t> bytes = wotm::dropin::encode(wotm_rollback::g_state, *k.state, g_baseline, first);
            wotm_sync::g_net->sendSnapshot(k.state->frame, bytes);
            std::fprintf(stderr, "[dropin] sent the state of frame %u: %zu bytes (save %.1f ms, encode %.1f ms)\n", k.state->frame, bytes.size(),
                         k.saveMs, ms(t1, clk::now()));
            g_encoder.busy = false;
        });
        g_pending = Saved{};
    }
    void sendState(Saved k)
    {
        g_pending = std::move(k);
        sendPending();
    }

    // a member at a boundary (`redo`: a frame run again by a rollback): the server's ask for the room's state, of the very frame asked
    // (two members' states of it are compared); with rollback, kept at that frame and sent once the frame is final
    void answerAsk(uint32_t frame, bool redo)
    {
        using Step = wotm::dropin::DonorAnswer::Step;
        sendPending();
        const uint32_t asked = wotm_sync::g_net->snapshotAsked();
        if (asked != g_lastAsk)   // a state kept for an earlier ask is of no use to this one
        {
            g_lastAsk = asked;
            g_kept = Saved{};
        }
        switch (g_answer.boundary(asked, frame, redo, wotm_rollback::on(), wotm_rollback::isFinal(asked)))
        {
        case Step::None:
            return;
        case Step::Keep:
            return saveState(g_kept, frame);
        case Step::Send:
            saveState(g_kept, frame);
            [[fallthrough]];
        case Step::SendKept:
            if (g_kept.state)
                return sendState(std::move(g_kept));
            [[fallthrough]];
        case Step::Late:
            g_kept = Saved{};
            std::fprintf(stderr, "[dropin] asked for the state of frame %u at frame %u: can't send it\n", asked, frame);
            return;
        }
    }

    // The host state a restore wrote that host code later uses as an array index or a length: in a state from another player's machine
    // every such value must be in range (else the restore is undone). The name of the first piece out of range, or "" when all are in.
    // `pc`: this PC's own at the boundary the state was saved at, which the restored CPU context must hold too
    std::string outOfRange(uint32_t pc)
    {
        if (wotm_rollback::g_ctx && wotm_rollback::g_ctx->pc != pc)
            return "CPU context";
        for (const uint32_t live : wotm_split4::g_hudLive)   // indexes g_hudAnim[4]
            if (live >= 4u)
                return "split screen";
        if (wotm_split4::g_hudPending.on)   // a HUD update paused midway: never at a frame boundary
            return "split screen";
        if (wotm_lms::g_book.slots() < 0 || wotm_lms::g_book.slots() > wotm::fightbook::kMaxSlots)
            return "lms: fight book";
        if (wotm_coop::g_views < 0 || wotm_coop::g_views > 4)   // views over the 4-entry view tables
            return "co-op: views";
        for (const int v : wotm_coop::g_map)   // indexes the 4-entry HUD swap and saved monster tables
            if (v < 0 || v > 3)
                return "co-op: view map";
        for (const wotm::seats::Seat &s : wotm_multi::g_seats)
            if (s.ai > 1u || s.haveAiDamage > 1u)
                return "seats 5 to 30: AI or player";
        return {};
    }

    // WOTM_DROPIN_SELFTEST=1 (an offline direct fight; tools/dropin_selftest.sh): at a fight boundary, for each value outOfRange checks,
    // a hostile state (the game's own, saved with that one value out of range) is restored and must be refused, and the game's own
    // must pass; one line per case, then the game stops

    void selfTest(R5900Context *ctx, uint32_t frame)
    {
        rb::State &st = wotm_rollback::g_state;
        rb::Snapshot good;
        st.save(good, frame);
        const uint32_t pc = ctx->pc;
        int passed = 0, cases = 0;
        auto refused = [&](const char *name, const std::function<void(rb::Snapshot &)> &hostile, const std::string &expect) {
            rb::Snapshot bad;
            hostile(bad);
            st.load(good);   // the game's own values again
            const bool loaded = st.load(bad);
            const std::string got = loaded ? outOfRange(pc) : "(not loaded)";
            st.load(good);
            const bool ok = got == expect;
            passed += ok;
            ++cases;
            std::fprintf(stderr, "[dropin] self-test: %s: %s%s\n", name, got.empty() ? "in range" : ("refused (" + got + ")").c_str(),
                         ok ? "" : (": FAILED, expected " + (expect.empty() ? std::string("in range") : expect)).c_str());
        };
        // a value set out of range in the live state, then saved as a whole state
        auto saved = [&](const std::function<void()> &set) { return [&, set](rb::Snapshot &bad) { set(); st.save(bad, frame); }; };
        refused("the game's own state", [&](rb::Snapshot &bad) { st.save(bad, frame); }, "");
        refused("CPU context pc", saved([&] { ctx->pc = pc + 4u; }), "CPU context");
        refused("split screen: HUD in RAM", saved([] { wotm_split4::g_hudLive[1] = 7u; }), "split screen");
        refused("split screen: HUD update paused", saved([] { wotm_split4::g_hudPending.on = true; }), "split screen");
        refused("co-op: views", saved([] { wotm_coop::g_views = 9; }), "co-op: views");
        refused("co-op: view map", saved([] { wotm_coop::g_map[2] = -1; }), "co-op: view map");
        refused("seats 5 to 30", saved([] { wotm_multi::g_seats[3].ai = 2; }), "seats 5 to 30: AI or player");
        refused("lms: fight book count", [&](rb::Snapshot &bad) {   // its count is private: written over the saved bytes (the last field)
            bad = good;
            for (size_t i = 0; i < st.size(); ++i)
                if (st.piece(i).name == "lms: fight book")
                {
                    const int32_t n = 99;
                    std::memcpy(bad.bytes.data() + bad.ends[i] - sizeof n, &n, sizeof n);
                }
        }, "lms: fight book");
        std::fprintf(stderr, "[dropin] self-test: %d of %d cases right\n", passed, cases);
        wotm_rollback::g_runtime->requestStop();
    }

    // the held music of a stream-first joiner loads now, once per fight: a later demotion keeps it
    void releaseMusic(const char *why)
    {
        if (!g_musicHeld)
            return;
        g_musicHeld = false;
        const size_t held = wotmSoundHoldMusic(false);
        std::fprintf(stderr, "[dropin] stream-first: the stage's music loads now (%s, %zu held load(s))\n", why, held);
    }

    // each boundary while the music is held: it loads once the promoted joiner is level with the fight, or at the cap
    void watchMusic(uint32_t frame)
    {
        const uint32_t rtt = wotm_sync::g_net->rttMs();
        g_musicWatch.sampleRtt(rtt);
        const uint32_t sealed = wotm_sync::g_net->firstMissing();   // sealed == frame + 1: at the newest sealed frame
        const uint32_t behind = sealed > frame + 1u ? sealed - frame - 1u : 0u;
        const double now = ms(g_firstFrameAt, clk::now());
        const bool playing = g_phase == Phase::Playing && !g_demoted;
        const auto r = g_musicWatch.update(now, playing, behind, rtt, g_musicLevelMs);
        if (r == wotm_net::MusicReleaseWatch::Release::Hold)
            return;
        const bool level = r == wotm_net::MusicReleaseWatch::Release::Level;
        std::fprintf(stderr, "[dropin] stream-first: %s at frame %u (%u frame(s) behind, round trip %u ms, base %u ms)\n",
                     level ? "level with the fight" : "30 s after promotion", frame, behind, rtt, g_musicWatch.baseRtt());
        releaseMusic(level ? "level with the fight" : "30 s after promotion");
    }

    // a joiner that can't go on: it leaves the fight at once (the server gives its seat back to the bot and frees it for the next
    // joiner) and shows why
    void giveUp(const std::string &why)
    {
        releaseMusic("left");
        wotm_sync::g_net->stop();
        wotm_sync::netFail(why);
    }

    // a stream-first joiner or demoted member whose game can't restore, catch up or hold pace keeps its seat and plays on from the copy's stream
    void stayThin(uint8_t *rdram, const std::string &why)
    {
        std::fprintf(stderr, "[dropin] stream-first: %s; staying on the stream\n", why.c_str());
        releaseMusic("stays on the stream");
        g_firstFrame = rb::Snapshot{};
        g_demoted = false;
        g_repairing = false;
        g_repairWatch.cancel();
        g_repairBase.clear();
        g_promoteRetry.disarm();
        g_phase = Phase::Off;
        wotm_sync::g_net->cancelRepair();
        wotm_sync::g_net->setThin(true);
        wotmThinStay(rdram);
    }

    // packs the fight's first frame with zstd so a repair-capable or demote-capable member can decode the copy's delta mid-fight
    // without keeping 49 MB raw
    void packRepairBase(const rb::Snapshot &s)
    {
        if (!(g_repairCapable || wotmDemoteCapable()) || !g_repairBase.empty())
            return;
        const auto t0 = clk::now();
        if (g_repairBase.pack(s))
            std::fprintf(stderr, "[dropin] repair base kept: %.1f KB from %.1f KB (%.1f ms)\n",
                         g_repairBase.compressedBytes() / 1024.0, g_repairBase.rawBytes() / 1024.0, ms(t0, clk::now()));
        else
            std::fprintf(stderr, "[dropin] repair base failed to pack; repair disabled\n");
    }

    // a demoted member whose device is slower than real time pauses its game on the full-rate stream for 30 s and retries catch-up
    // (section 8.2), asking the copy for a fresh state instead of resuming 30 s+ behind, unless stays=1 (demotedForGood) or retries
    // are exhausted, in which case it stays on the stream permanently
    void pauseDemoteOrStay(uint8_t *rdram, uint32_t frame, uint32_t gap, const std::string &why)
    {
        using Status = wotm_net::MatchClient::Status;
        if (!g_demoted || !g_demoteRetry.canRetry(wotm_sync::g_net->demotedForGood()))
            return stayThin(rdram, why);
        g_demoteRetry.recordRetry();
        std::fprintf(stderr, "[dropin] demotion: %s (gap %u); pausing game for %.0f s on full-rate stream (retry %u/%u)\n",
                     why.c_str(), gap, wotm_net::DemoteRetryWatch::kRetryWaitMs / 1000.0, g_demoteRetry.retries(),
                     wotm_net::DemoteRetryWatch::kMaxRetries);
        if (!wotmThinWaitFor(rdram, wotm_net::DemoteRetryWatch::kRetryWaitMs) || wotm_sync::stopRequested())
            return;
        if (wotm_sync::g_net->demotedForGood())
            return stayThin(rdram, "demoted again within 30 s");
        if (!g_repairBase.empty())
        {
            const auto t0 = clk::now();
            wotm_sync::g_net->requestPromoteState();
            std::vector<uint8_t> bytes;
            uint32_t stateFrame = 0;
            bool got = false;
            wotm_net::StateWaitWatch waitWatch;
            waitWatch.reset(0.0, wotm_sync::g_net->snapshotBytesReceived());
            while (!(got = got || wotm_sync::g_net->snapshot(bytes, stateFrame)))
            {
                if (wotm_sync::stopRequested())
                    return;
                if (wotm_sync::g_net->status() != Status::Running)
                    return wotm_sync::netFail(wotm_sync::g_net->message());
                if (wotm_sync::g_net->demotedForGood())
                    return stayThin(rdram, "demoted again within 30 s");
                if (!got && waitWatch.timedOut(ms(t0, clk::now()), wotm_sync::g_net->snapshotBytesReceived()))
                    return stayThin(rdram, "fresh copy state for demotion retry did not arrive in time");
                if (!wotmThinStep())
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const auto t1 = clk::now();
            rb::Snapshot firstFrame;
            if (!g_repairBase.unpack(firstFrame))
                return stayThin(rdram, "first-frame base for demotion retry could not be unpacked");
            rb::Snapshot s;
            std::string err;
            if (!wotm::dropin::decode(wotm_rollback::g_state, firstFrame, g_baseline.firstFrameHash, PS2_RAM_SIZE, bytes.data(), bytes.size(),
                                      s, err) ||
                s.frame != stateFrame)
                return stayThin(rdram, "fresh copy state for demotion retry can't be read (" + err + ")");
            const uint32_t pc = wotm_rollback::g_ctx->pc;
            if (!wotm_rollback::g_state.load(s))
            {
                wotm_rollback::g_state.load(firstFrame);
                return stayThin(rdram, "fresh copy state for demotion retry can't be restored on this PC");
            }
            if (const std::string bad = outOfRange(pc); !bad.empty())
            {
                wotm_rollback::g_state.load(firstFrame);
                return stayThin(rdram, "fresh copy state for demotion retry has values this game can't use (" + bad + ")");
            }
            wotm_sync::g_net->restored(s.frame);
            wotm_rollback::droppedIn(s.frame);
            wotm_sync::g_netHashFrom = (s.frame / wotm_sync::kNetHashFrames + 1u) * wotm_sync::kNetHashFrames;
            frame = s.frame;
            std::fprintf(stderr, "[dropin] demotion: restored fresh copy state of frame %u (%zu bytes, waited %.0f ms, restore %.1f ms)\n",
                         s.frame, bytes.size(), ms(t0, t1), ms(t1, clk::now()));
        }
        const auto now = clk::now();
        const uint32_t newest = wotm_sync::g_net->firstMissing();
        const uint32_t newGap = newest > frame ? newest - frame : 0u;
        g_restoredAt = now;
        g_restoredFrame = frame;
        g_gapMark = {now, 0xFFFFFFFFu};
        g_demoteCatchUp.reset(ms(g_firstFrameAt, now), newGap);
        g_phase = Phase::CatchingUp;
        wotmThinPhase(1);
        std::fprintf(stderr, "[dropin] demotion: retrying catch-up after %.0f s on stream (frame %u, gap %u)\n",
                     wotm_net::DemoteRetryWatch::kRetryWaitMs / 1000.0, frame, newGap);
        wotmThinStep();
    }

    // a repaired member loads the copy's state at a frame boundary, drops kept rollback states and predictions, and runs unpaced to its present
    void restoreRepairState(uint8_t *rdram, const std::vector<uint8_t> &bytes, uint32_t stateFrame)
    {
        (void)rdram;
        if (g_repairBase.empty())
            return giveUp("this PC has no first-frame base to apply the copy's repair state; join again");
        if (!wotm_sync::g_net->inputsKeptFrom(stateFrame))
            return giveUp("the copy's repair state is older than this PC's kept inputs; join again");
        const auto t0 = clk::now();
        rb::Snapshot firstFrame;
        if (!g_repairBase.unpack(firstFrame))
            return giveUp("this PC's first-frame base for repair could not be unpacked; join again");
        const auto t1 = clk::now();
        rb::Snapshot s;
        std::string why;
        if (!wotm::dropin::decode(wotm_rollback::g_state, firstFrame, g_baseline.firstFrameHash, PS2_RAM_SIZE, bytes.data(), bytes.size(), s,
                                  why))
            return giveUp("the copy's repair state can't be read (" + why + "); join again");
        if (s.frame != stateFrame)
            return giveUp("the copy's repair state frame did not match; join again");
        const auto t2 = clk::now();
        const uint32_t pc = wotm_rollback::g_ctx->pc;
        if (!wotm_rollback::g_state.load(s))
        {
            wotm_rollback::g_state.load(firstFrame);
            return giveUp("the copy's repair state can't be restored on this PC; join again");
        }
        if (const std::string bad = outOfRange(pc); !bad.empty())
        {
            wotm_rollback::g_state.load(firstFrame);
            return giveUp("the copy's repair state has values this game can't use (" + bad + "); join again");
        }
        g_restoredAt = clk::now();
        g_restoredFrame = s.frame;
        g_repairStateFrame = stateFrame;
        g_repairing = true;
        wotm_sync::g_net->restored(s.frame);
        wotm_rollback::droppedIn(s.frame);
        wotm_sync::g_netHashFrom = (s.frame / wotm_sync::kNetHashFrames + 1u) * wotm_sync::kNetHashFrames;
        g_gapMark = {g_restoredAt, 0xFFFFFFFFu};
        g_phase = Phase::CatchingUp;
        std::fprintf(stderr, "[dropin] repair: restored the copy's state of frame %u: %zu bytes, unpack %.1f ms, decode %.1f ms, restore %.1f ms\n",
                     s.frame, bytes.size(), ms(t0, t1), ms(t1, t2), ms(t2, g_restoredAt));
    }

    // a joiner at its first frame: waits for the room's state, rebuilds it on that frame and restores it
    void restoreRoomState(uint8_t *rdram)
    {
        using Status = wotm_net::MatchClient::Status;
        if (!g_streamFirst)
        {
            wotm_netstatus::g_waiting = true;
            wotm_netstatus::setMessage(g_watcher ? "Getting the fight's state" : "Joining the fight: getting its state");
        }
        std::vector<uint8_t> bytes;
        uint32_t frame = 0;
        const auto t0 = clk::now();
        // the state names the streams this PC's first frame held by their place there (wotm_dropin.hpp), so it is rebuilt while their samples
        // still load: the music is only what the fight sounds like
        bool got = false;   // the state, copied once
        wotm_net::StateWaitWatch waitWatch;
        waitWatch.reset(0.0, wotm_sync::g_net->snapshotBytesReceived());
        while (!(got = got || wotm_sync::g_net->snapshot(bytes, frame)))
        {
            if (wotm_sync::stopRequested())
                return;
            if (wotm_sync::g_net->status() != Status::Running)
                return wotm_sync::netFail(wotm_sync::g_net->message());
            if (g_streamFirst)
            {
                if (!got && waitWatch.timedOut(ms(t0, clk::now()), wotm_sync::g_net->snapshotBytesReceived()))
                    return stayThin(rdram, "the fight's state stalled or did not arrive in time");
                if (!wotmThinStep())
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const auto t1 = clk::now();
        rb::Snapshot s;
        std::string why;
        if (!wotm::dropin::decode(wotm_rollback::g_state, g_firstFrame, g_baseline.firstFrameHash, PS2_RAM_SIZE, bytes.data(), bytes.size(), s,
                                  why))
        {
            if (g_streamFirst)
                return stayThin(rdram, "the fight's state can't be read (" + why + ")");
            return giveUp("the fight's state can't be read (" + why + "); " + (g_watcher ? "watch again" : "join again"));
        }
        const auto t2 = clk::now();
        const uint32_t pc = wotm_rollback::g_ctx->pc;
        if (!wotm_rollback::g_state.load(s))
        {   // a piece refused midway leaves the ones before it written: this PC's own first frame comes back before it stops
            wotm_rollback::g_state.load(g_firstFrame);
            if (g_streamFirst)
                return stayThin(rdram, "the fight's state can't be restored on this PC");
            return giveUp("the fight's state can't be restored on this PC; join again");
        }
        if (const std::string bad = outOfRange(pc); !bad.empty())
        {   // nothing has used it yet: this PC's own first frame comes back before it stops
            wotm_rollback::g_state.load(g_firstFrame);
            if (g_streamFirst)
                return stayThin(rdram, "the fight's state has values this game can't use (" + bad + ")");
            return giveUp("the fight's state has values this game can't use (" + bad + "); join again");
        }
        packRepairBase(g_firstFrame);
        if (g_referee)   // the server's copy started mid-fight sends its states XORed with it, as one started with the fight does
            g_donorFirst = std::move(g_firstFrame);
        g_firstFrame = rb::Snapshot{};   // 49 MB no longer needed
        g_restoredAt = clk::now();
        g_restoredFrame = s.frame;
        wotm_sync::g_net->restored(s.frame);
        wotm_rollback::droppedIn(s.frame);
        wotm_sync::g_netHashFrom = (s.frame / wotm_sync::kNetHashFrames + 1u) * wotm_sync::kNetHashFrames;
        g_gapMark = {g_restoredAt, 0xFFFFFFFFu};
        g_phase = Phase::CatchingUp;
        if (g_streamFirst)
            wotmThinPhase(1);
        if (!g_streamFirst)
            wotm_netstatus::g_waiting = false;
        std::fprintf(stderr, "[dropin] restored the state of frame %u: %zu bytes, waited %.0f ms, decode %.1f ms, restore %.1f ms\n", s.frame,
                     bytes.size(), ms(t0, t1), ms(t1, t2), ms(t2, g_restoredAt));
        if (g_streamFirst)
            wotmThinStep();
    }

    // a joiner catching up, at each boundary: ready once close to the newest frame its inputs allow; gives up when the gap keeps growing
    void catchUp(uint8_t *rdram, uint32_t frame)
    {
        const uint32_t newest = wotm_sync::g_net->firstMissing(), gap = newest > frame ? newest - frame : 0u;
        if (g_repairing)
        {
            wotm_netstatus::setMessage("Repairing the fight (" + std::to_string(gap) + " frames to go)");
            if (gap <= wotm_rollback::window())
            {
                const double secs = ms(g_restoredAt, clk::now()) / 1000.0;
                g_repairing = false;
                g_phase = Phase::Playing;
                wotm_netstatus::setMessage("");
                wotm_sync::g_netHashFrom = (frame / wotm_sync::kNetHashFrames + 1u) * wotm_sync::kNetHashFrames;
                wotm_sync::g_net->repaired(g_repairStateFrame);
                std::fprintf(stderr, "[dropin] repair: caught up at frame %u (%u frames in %.1f s, %.2f frames a second), reported repaired(%u)\n",
                             frame, frame - g_restoredFrame, secs, secs > 0 ? (frame - g_restoredFrame) / secs : 0.0, g_repairStateFrame);
                return;
            }
            const auto now = clk::now();
            if (gap < g_gapMark.gap)
                g_gapMark = {now, gap};
            else if (ms(g_gapMark.at, now) > kGiveUpSec * 1000.0)
                giveUp("this device can't catch up after a repair; join again");
            return;
        }
        if (streamingHidden())
        {
            wotmThinStep();
            if (gap <= wotm_net::PromoteWatch::kMaxBehind)
            {
                const auto now = clk::now();
                const double secs = ms(g_restoredAt, now) / 1000.0;
                const double frameMs = wotm_net::PromoteWatch::clockFrameMs(wotm_sync::g_fixedStep);
                g_phase = Phase::Holding;
                wotmThinPhase(2);
                g_holdingAt = now;
                g_promoteWatch.reset();
                g_promoteWatch.update(frame, newest, wotm_rollback::window(), ms(g_firstFrameAt, now), frameMs);
                std::fprintf(stderr, "[dropin] %s: caught up at frame %u (%u frames in %.1f s, %.2f frames a second), holding before promotion\n",
                             g_demoted ? "demotion" : "stream-first", frame, frame - g_restoredFrame, secs, secs > 0 ? (frame - g_restoredFrame) / secs : 0.0);
                return;
            }
            const auto now = clk::now();
            if (g_demoted)
            {
                if (g_demoteCatchUp.stalled(ms(g_firstFrameAt, now), gap))
                    pauseDemoteOrStay(rdram, frame, gap, "device slower than real time");
                return;
            }
            if (gap < g_gapMark.gap)
                g_gapMark = {now, gap};
            else if (ms(g_gapMark.at, now) > kGiveUpSec * 1000.0)
                stayThin(rdram, "this device can't catch up with the fight (it falls further behind)");
            return;
        }
        wotm_netstatus::setMessage((g_watcher ? "Catching up with the fight (" : "Joining the fight: catching up (") + std::to_string(gap) + " frames to go)");
        if (gap <= kReadyWithin + wotm_sync::g_net->delay())
        {
            const double secs = ms(g_restoredAt, clk::now()) / 1000.0;
            // a spectator takes no seat: from here it is paced, drawn and heard. The server's copy started mid-fight plays on as the
            // copy started with the fight does (it answers the state asks: the restore gave it the baseline to encode one)
            if (g_watcher)
            {
                g_phase = g_referee ? Phase::Playing : Phase::Watching;
                wotm_netstatus::setMessage("");
                std::fprintf(stderr, "[dropin] caught up at frame %u: %u frames in %.1f s (%.2f frames a second), %s\n", frame,
                             frame - g_restoredFrame, secs, secs > 0 ? (frame - g_restoredFrame) / secs : 0.0,
                             g_referee ? "the server's copy" : "watching");
                return;
            }
            wotm_sync::g_net->ready(frame);
            g_phase = Phase::Ready;
            wotm_netstatus::setMessage("Joining the fight: taking your seat");
            std::fprintf(stderr, "[dropin] caught up at frame %u: %u frames in %.1f s (%.2f frames a second), ready\n", frame,
                         frame - g_restoredFrame, secs, secs > 0 ? (frame - g_restoredFrame) / secs : 0.0);
            return;
        }
        const auto now = clk::now();
        if (gap < g_gapMark.gap)
            g_gapMark = {now, gap};
        else if (ms(g_gapMark.at, now) > kGiveUpSec * 1000.0)
            giveUp("this device can't catch up with the fight (it falls further behind); try again later");
    }

    // a stream-first joiner or demoted member holding at the sealed frames: promotes once it has held pace (>= 95% of frame rate) for 2 s continuously
    void holdForPromote(uint8_t *rdram, uint32_t frame)
    {
        const auto now = clk::now();
        const double frameMs = wotm_net::PromoteWatch::clockFrameMs(wotm_sync::g_fixedStep);
        const uint32_t sealed = wotm_sync::g_net->firstMissing();
        const bool seated = !g_joiner || wotm_sync::g_net->takeoverFrame() != wotm_net::MatchClient::kNoFrame;
        if (g_promoteWatch.update(frame, sealed, wotm_rollback::window(), ms(g_firstFrameAt, now), frameMs) && seated)
        {
            wotm_sync::g_net->promote(frame);
            g_promoteRetry.arm(ms(g_firstFrameAt, now));
            const unsigned drawn = wotmThinEnd();
            const bool wasDemoted = g_demoted;
            g_demoted = false;
            g_phase = Phase::Playing;
            g_musicWatch.promoted(ms(g_firstFrameAt, now));
            if (wasDemoted)
                std::fprintf(stderr, "[dropin] demotion: promoted back at frame %u (%.0f ms after demotion, %u stream frame(s) drawn)\n",
                             frame, ms(g_restoredAt, now), drawn);
            else
                std::fprintf(stderr, "[dropin] stream-first: promoted at frame %u (%.0f ms after first frame, %.0f ms after restore, %u stream frame(s) drawn)\n",
                             frame, ms(g_firstFrameAt, now), ms(g_restoredAt, now), drawn);
            return;
        }
        wotmThinStep();
        if (wotm_net::PromoteWatch::holdTimedOut(ms(g_holdingAt, now)))
        {
            const uint32_t gap = sealed > frame ? sealed - frame : 0u;
            pauseDemoteOrStay(rdram, frame, gap, !seated ? "the seat takeover never arrived" : "this device can't hold the fight's pace");
        }
    }

    // the server's copy: every seat's kills and deaths from the fight book (wotm_world.inc), sent whenever they change; the server hears
    // no one else's
    void reportScore(uint32_t frame)
    {
        static std::vector<uint16_t> sentKills, sentDeaths;
        if (!wotm_world::wanted())
            return;
        const int seats = std::min(wotm_sync::g_net->players(), wotm::fightbook::kMaxSlots);
        std::vector<uint16_t> kills(static_cast<size_t>(std::max(seats, 0))), deaths(kills.size());
        for (size_t s = 0; s < kills.size(); ++s)
        {
            kills[s] = static_cast<uint16_t>(std::clamp(wotm_lms::g_book.kills(static_cast<int>(s)), 0, 0xFFFF));
            deaths[s] = static_cast<uint16_t>(std::clamp(wotm_lms::g_book.deaths(static_cast<int>(s)), 0, 0xFFFF));
        }
        if (kills == sentKills && deaths == sentDeaths)
            return;
        sentKills = kills, sentDeaths = deaths;
        wotm_sync::g_net->sendScore(frame, kills, deaths);
    }

    // rtMain's frame boundary, right after wotm_rollback::boundary and before wotm_sync::frame
    void boundary(uint8_t *rdram, R5900Context *ctx)
    {
        if (g_referee && wotm_sync::g_levelLoaded && GPR_U32(ctx, 31) - kFightLoop < kFightLoopSize)
            reportScore(wotm_sync::g_index);
        if (g_selfTest && wotm_sync::g_levelLoaded && wotm_sync::g_index >= 60u && GPR_U32(ctx, 31) - kFightLoop < kFightLoopSize)
        {
            if (wotm_rollback::g_state.size() == 0)
            {
                wotm_rollback::g_ctx = ctx;
                wotm_rollback::addPieces(rdram, ctx);
            }
            g_selfTest = false;
            return selfTest(ctx, wotm_sync::g_index);
        }
        if (g_phase == Phase::Off || !wotm_sync::g_levelLoaded || GPR_U32(ctx, 31) - kFightLoop >= kFightLoopSize)
            return;
        if (wotm_rollback::resimulating())   // a redo passing the frame asked keeps its corrected state; nothing else happens in one
        {
            if (g_phase == Phase::Playing)
                answerAsk(wotm_sync::g_index, true);
            return;
        }
        if (wotm_rollback::g_state.size() == 0)
        {
            wotm_rollback::g_ctx = ctx;
            wotm_rollback::addPieces(rdram, ctx);
        }
        const uint32_t frame = wotm_sync::g_index;
        if (g_musicHeld)
            watchMusic(frame);
        if (g_phase == Phase::FirstFrame)
        {
            if (frame >= g_firstFrameMax)
            {
                std::fprintf(stderr, "[dropin] the fight's first boundary came at frame %u, past its neutral frames (%u): drop-in off\n", frame,
                             g_firstFrameMax);
                g_phase = Phase::Off;
                if (g_streamFirst)
                {
                    wotmThinBegin();
                    stayThin(rdram, "its first frame came too late");
                }
                else if (g_joiner)
                    giveUp("this PC can't join the fight in progress (its first frame came too late); join again");
                return;
            }
            const auto t0 = clk::now();
            rb::Snapshot s;
            wotm_rollback::g_state.save(s, frame);
            // a member's base to send from; a joiner's first-frame hash, which the state it waits for must name (and its base once seated)
            g_baseline = wotm::dropin::baselineOf(wotm_rollback::g_state, s);
            if (g_joiner)
                g_firstFrame = std::move(s);
            else
            {
                packRepairBase(s);
                if (g_referee)   // the server's copy keeps the whole first frame (49 MB) to send its states XORed with it
                    g_donorFirst = std::move(s);
            }
            g_firstFrameAt = clk::now();
            std::fprintf(stderr, "[dropin] first frame %u kept (%.1f ms)\n", frame, ms(t0, g_firstFrameAt));
            if (g_streamFirst)
                wotmThinBegin();
            g_phase = g_joiner ? Phase::Waiting : g_watcher && !g_referee ? Phase::Watching : Phase::Playing;
        }
        if (g_phase == Phase::Waiting)
            return restoreRoomState(rdram);
        if (wotmDemoteCapable())
        {
            const uint32_t demAt = wotm_sync::g_net->demotedAt();
            const auto ev = g_demoteWatch.poll(demAt, wotm_sync::g_net->demotedForGood());
            if (ev == wotm_net::DemoteWatch::Event::StayThin)
            {
                std::fprintf(stderr, "[dropin] demotion: server demoted seat at frame %u for good (local frame %u)\n", demAt, frame);
                return stayThin(rdram, "demoted again within 30 s");
            }
            if (ev == wotm_net::DemoteWatch::Event::CatchUp)
            {
                const auto now = clk::now();
                const uint32_t newest = wotm_sync::g_net->firstMissing();
                const uint32_t gap = newest > frame ? newest - frame : 0u;
                g_promoteRetry.disarm();
                g_repairing = false;
                g_repairWatch.cancel();
                wotm_sync::g_net->cancelRepair();
                g_demoted = true;
                g_restoredAt = now;
                g_restoredFrame = frame;
                g_gapMark = {now, 0xFFFFFFFFu};
                g_demoteCatchUp.reset(ms(g_firstFrameAt, now), gap);
                g_demoteRetry.reset();
                g_phase = Phase::CatchingUp;
                wotmThinBegin();
                wotmThinPhase(1);
                std::fprintf(stderr, "[dropin] demotion: server demoted seat at frame %u (local frame %u, %u behind); drawing stream while catching up hidden\n",
                             demAt, frame, demAt > frame ? demAt - frame : 0u);
                wotmThinStep();
                return;
            }
        }
        if (g_phase == Phase::CatchingUp)
            return catchUp(rdram, frame);
        if (g_phase == Phase::Holding)
            return holdForPromote(rdram, frame);
        if (g_phase == Phase::Watching)
        {
            // a spectator that fell far behind (a slow stretch, a tab in the background) runs unpaced again until it is close; it is never
            // asked for the state and takes no seat
            const uint32_t newest = wotm_sync::g_net->firstMissing();
            if (newest > frame + kWatchBehind)
            {
                g_phase = Phase::CatchingUp;
                g_restoredAt = clk::now();
                g_restoredFrame = frame;
                g_gapMark = {g_restoredAt, 0xFFFFFFFFu};
                std::fprintf(stderr, "[dropin] watching %u frames behind at frame %u: catching up\n", newest - frame, frame);
            }
            return;
        }
        if (g_phase == Phase::Ready)
        {
            const uint32_t t = wotm_sync::g_net->takeoverFrame();
            if (t == wotm_net::MatchClient::kNoFrame)
            {
                // the server seats a joiner only close to the room: one whose inputs show it behind catches up again, else it says again
                // where it is
                if (wotm_sync::g_net->firstMissing() > frame + kReadyWithin + wotm_sync::g_net->delay())
                {
                    g_phase = Phase::CatchingUp;
                    g_gapMark = {clk::now(), 0xFFFFFFFFu};
                    return;
                }
                if (frame % kReadyAgain == 0u)
                    wotm_sync::g_net->ready(frame);
            }
            if (t == wotm_net::MatchClient::kNoFrame || frame + 1u < t)
                return;
            g_phase = Phase::Playing;
            wotm_netstatus::setMessage("");
            std::fprintf(stderr, "[dropin] seat %d is this player's from frame %u (%.1f s after the restore)\n",
                         wotm_sync::g_net->localPlayer() + 1, t, ms(g_restoredAt, clk::now()) / 1000.0);
        }
        if (g_promoteRetry.active())
        {
            const auto act = g_promoteRetry.step(*wotm_sync::g_net, frame, ms(g_firstFrameAt, clk::now()));
            if (act == wotm_net::PromoteRetry::Action::Resend)
                std::fprintf(stderr, "[dropin] stream-first: stream still arriving after promote; resending promote at frame %u (retry %u)\n",
                             frame, g_promoteRetry.retries());
            else if (act == wotm_net::PromoteRetry::Action::Exhausted)
            {
                std::fprintf(stderr, "[dropin] stream-first: server still sending stream after %u promote retries; falling back to stream\n",
                             g_promoteRetry.retries());
                return stayThin(rdram, "the server kept this seat on the stream after promote retries");
            }
        }
        if (g_repairCapable && g_phase == Phase::Playing)
        {
            const uint32_t repAt = wotm_sync::g_net->repairAt();
            if (repAt != wotm_net::MatchClient::kNoFrame && (repAt != g_repairWatch.lastRepairAt() || g_repairWatch.waiting()))
            {
                std::vector<uint8_t> snapBytes;
                uint32_t snapFrame = 0;
                const bool snapReady = wotm_sync::g_net->snapshot(snapBytes, snapFrame);
                const auto rev = g_repairWatch.poll(repAt, snapReady, ms(g_firstFrameAt, clk::now()), wotm_sync::g_net->snapshotBytesReceived());
                if (rev == wotm_net::RepairWatch::Event::Wait)
                {
                    wotm_netstatus::setMessage("Resyncing with the fight");
                    std::fprintf(stderr, "[dropin] repair: server reported desync at frame %u (local frame %u); waiting for copy state\n", repAt, frame);
                }
                else if (rev == wotm_net::RepairWatch::Event::Ready)
                    return restoreRepairState(rdram, snapBytes, snapFrame);
                else if (rev == wotm_net::RepairWatch::Event::TimedOut)
                    return giveUp("the copy's repair state did not arrive in time; join again");
            }
        }
        if (g_repairWatch.waiting())
            return;
        answerAsk(frame, false);
    }
}
