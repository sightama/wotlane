// ABOUTME: Stream-first join promotion gate (tier 1 step 6): decides when a background game has caught up to the sealed frames
// ABOUTME: and held at least 95% of the fight's frame rate for 2 s continuously, so the seat can switch from the copy's stream to it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <vector>

namespace wotm_net
{
    // Visibility and ownership predicates for thin, stream-first, and demoted clients:
    // - thinActive: true while drawing the copy's stream (plain thin client, stream-first joiner before promotion, or demoted member).
    // - streamFirstHidden: true only while a running game is catching up hidden behind the copy's stream (flag off -> always false).
    struct ThinMode
    {
        static constexpr bool thinActive(bool thin, bool streamStarted, bool promoted)
        {
            return (thin || streamStarted) && !promoted;
        }
        static constexpr bool streamFirstHidden(bool enabled, bool streamStarted, bool promoted)
        {
            return enabled && streamStarted && !promoted;
        }
    };

    // A thin client's wait for the server's drawing: once frames have come, none for kReconnectingMs means the drawing stopped (the
    // server's copy left and another is starting, ServerConfig::copyRestart), and the client says it is reconnecting until the next
    // frame. Before the first frame the level is still loading: nothing to say
    class SceneGapWatch
    {
    public:
        static constexpr double kReconnectingMs = 5000.0;   // past a stage load's stop (up to 2.5 s) with room for a loaded device

        void frame(double nowMs)
        {
            lastMs_ = nowMs;
            seen_ = true;
        }
        bool reconnecting(double nowMs) const { return seen_ && nowMs - lastMs_ >= kReconnectingMs; }

    private:
        double lastMs_ = 0.0;
        bool seen_ = false;
    };

    // A thin client's "Reconnecting" line as the server's drawing stops and comes back (SceneGapWatch): the line while it waits and, while
    // its game is stopped (it shows only the server's frames: a thin client, or a stream-first one that stays on the stream), the
    // watchdog held, so that a stopped game is not taken for a stuck one. say() gives what changes; end(): the match is over or the game
    // took over, so the line and the hold go without saying the drawing came back
    class ReconnectingLine
    {
    public:
        struct Change
        {
            bool show = false, hide = false, hold = false, release = false, saidStopped = false, saidBack = false;
        };

        Change say(bool on, bool stopped)
        {
            Change c;
            if (on != shown_)
            {
                shown_ = on;
                c.show = on, c.hide = !on, c.saidStopped = on, c.saidBack = !on;
            }
            if (on && stopped && !held_)   // held while the line is up and the game stopped, released as soon as either ends
                held_ = c.hold = true;
            else if (!(on && stopped) && held_)
                held_ = false, c.release = true;
            return c;
        }
        Change end()
        {
            Change c;
            c.hide = shown_, c.release = held_;
            shown_ = held_ = false;
            return c;
        }
        bool shown() const { return shown_; }
        bool held() const { return held_; }

    private:
        bool shown_ = false, held_ = false;
    };

    // Tracks progress while waiting for a room state transfer: resets its idle clock whenever snapshot bytes advance,
    // timing out only after kStallMs without progress (or kHardMaxMs total to bound an infinitely trickling transfer).
    class StateWaitWatch
    {
    public:
        static constexpr double kStallMs = 25000.0;
        static constexpr double kHardMaxMs = 120000.0;

        void reset(double nowMs, uint64_t bytes = 0u)
        {
            startedMs_ = lastProgressMs_ = nowMs;
            lastBytes_ = bytes;
        }

        bool timedOut(double nowMs, uint64_t bytes)
        {
            if (bytes > lastBytes_)
            {
                lastBytes_ = bytes;
                lastProgressMs_ = nowMs;
            }
            return (nowMs - lastProgressMs_ > kStallMs) || (nowMs - startedMs_ > kHardMaxMs);
        }

    private:
        double startedMs_ = 0.0;
        double lastProgressMs_ = 0.0;
        uint64_t lastBytes_ = 0u;
    };

    // Tracks server Demote{frame, stays} events for a clock member: fires once per new demotion frame.
    class DemoteWatch
    {
    public:
        enum class Event { None, CatchUp, StayThin };
        static constexpr uint32_t kNoFrame = 0xFFFFFFFFu;

        void reset() { lastFrame_ = kNoFrame; }

        Event poll(uint32_t demotedFrame, bool forGood)
        {
            if (demotedFrame == kNoFrame || demotedFrame == lastFrame_)
                return Event::None;
            lastFrame_ = demotedFrame;
            return forGood ? Event::StayThin : Event::CatchUp;
        }

    private:
        uint32_t lastFrame_ = kNoFrame;
    };

    // Fast stall detector for a demoted member catching up hidden: if the gap to the sealed frames does not shrink below its
    // best value within kGiveUpMs (2.5 s, vs 15 s for a joiner), the device is slower than real time and stops the hidden game so
    // the stream can run at full rate instead of being throttled by slow catch-up frames.
    class DemoteCatchUpGate
    {
    public:
        static constexpr double kGiveUpMs = 2500.0;

        void reset(double nowMs, uint32_t initialGap)
        {
            bestAtMs_ = nowMs;
            bestGap_ = initialGap;
        }

        bool stalled(double nowMs, uint32_t gap)
        {
            if (gap < bestGap_)
            {
                bestGap_ = gap;
                bestAtMs_ = nowMs;
                return false;
            }
            return nowMs - bestAtMs_ > kGiveUpMs;
        }

    private:
        double bestAtMs_ = 0.0;
        uint32_t bestGap_ = 0xFFFFFFFFu;
    };

    // Tracks 30 s stream-wait retries after a demoted game paused because the device was slower than real time (section 8.2):
    // never retries when stays=1 (demotedForGood), and caps retries so retained inputs stay bounded.
    class DemoteRetryWatch
    {
    public:
        static constexpr double kRetryWaitMs = 30000.0;
        static constexpr unsigned kMaxRetries = 10u;

        void reset() { retries_ = 0u; }
        unsigned retries() const { return retries_; }
        bool canRetry(bool forGood) const { return !forGood && retries_ < kMaxRetries; }
        void recordRetry() { ++retries_; }

    private:
        unsigned retries_ = 0u;
    };

    // Parses WOTM_FRAMESPIN: either a constant "<ms>" (applied on every fight frame) or comma-separated frame windows
    // "<ms>@<from>-<to>[,...]" (applied on fight frames from..to inclusive, for testing temporary stalls and demotion recovery).
    class FrameSpinSchedule
    {
    public:
        struct Window
        {
            double ms = 0.0;
            uint32_t from = 0u;
            uint32_t to = 0xFFFFFFFFu;
        };

        static FrameSpinSchedule parse(const char *spec)
        {
            FrameSpinSchedule out;
            if (!spec || !*spec)
                return out;
            const char *p = spec;
            while (*p)
            {
                while (*p == ' ' || *p == ',')
                    ++p;
                if (!*p)
                    break;
                char *end = nullptr;
                const double ms = std::strtod(p, &end);
                if (end == p)
                    break;
                Window w;
                w.ms = ms > 0.0 ? ms : 0.0;
                p = end;
                if (*p == '@')
                {
                    ++p;
                    char *e1 = nullptr;
                    const unsigned long f = std::strtoul(p, &e1, 10);
                    if (e1 == p || *e1 != '-')
                        break;
                    char *e2 = nullptr;
                    const unsigned long t = std::strtoul(e1 + 1, &e2, 10);
                    if (e2 == e1 + 1)
                        break;
                    w.from = static_cast<uint32_t>(f);
                    w.to = static_cast<uint32_t>(t);
                    p = e2;
                }
                if (w.ms > 0.0 && w.from <= w.to)
                    out.windows_.push_back(w);
                while (*p && *p != ',')
                    ++p;
            }
            return out;
        }

        double msFor(uint32_t frame) const
        {
            for (const Window &w : windows_)
                if (frame >= w.from && frame <= w.to)
                    return w.ms;
            return 0.0;
        }

    private:
        std::vector<Window> windows_;
    };

    // Tracks a stream-first joiner's game boundaries (frame, sealed, rollback window, wall time) and returns true once the game
    // stays within its window of the sealed frames at >= kMinPacePct% of the server clock's frame rate for kHoldMs continuously.
    class PromoteWatch
    {
    public:
        static constexpr double kHoldMs = 2000.0;
        static constexpr uint32_t kMinPacePct = 95u;
        static constexpr double kMinPace = 0.95;
        static constexpr double kPaceEps = 1e-6;
        static constexpr double kWaitStateMs = 25000.0;   // stream-first: fall back to stream if room state never arrives
        static constexpr double kHoldTimeoutMs = 30000.0; // stream-first: unconditional fallback if Holding never promotes
        static constexpr uint32_t kMaxBehind = 4u;        // sealed - frame allowed (sealed == frame + 1 is at the newest sealed frame)
        static constexpr uint32_t kMaxAheadSlack = 2u;    // small slack past sealed + window when a rollback window steps down

        // Server clock seal period for fixed-step `step` (matches proto::frameMs(step) and Server's framePeriod(m.step),
        // independent of Turbo modifiers).
        static constexpr double clockFrameMs(int fixedStep) { return static_cast<double>(fixedStep) * 1000.0 / 60.0; }
        static constexpr bool waitTimedOut(double waitedMs) { return waitedMs > kWaitStateMs; }
        static constexpr bool holdTimedOut(double heldWallMs) { return heldWallMs > kHoldTimeoutMs; }

        // True when `frame` is at the sealed frames (not more than kMaxBehind behind `sealed`, nor past `sealed + window + slack`).
        static bool inWindow(uint32_t frame, uint32_t sealed, uint32_t window)
        {
            if (sealed == 0u)
                return false;
            const uint32_t behind = sealed > frame ? sealed - frame : 0u;
            const uint32_t ahead = frame > sealed ? frame - sealed : 0u;
            return behind <= kMaxBehind && ahead <= window + kMaxAheadSlack;
        }

        void reset() { samples_.clear(); }
        bool holding() const { return !samples_.empty(); }
        double heldMs(double nowMs) const { return samples_.empty() ? 0.0 : std::max(0.0, nowMs - samples_.front().ms); }

        // Records one present rtMain frame boundary. Returns true once the trailing kHoldMs window stayed inside inWindow()
        // without interruption and advanced at least kMinPacePct% of (elapsed / frameMs) frames.
        bool update(uint32_t frame, uint32_t sealed, uint32_t window, double nowMs, double frameMs)
        {
            if (frameMs <= 0.0 || !inWindow(frame, sealed, window))
            {
                reset();
                return false;
            }
            if (!samples_.empty() && (frame < samples_.back().frame || nowMs < samples_.back().ms))
                reset();
            samples_.push_back({frame, nowMs});
            while (samples_.size() >= 2u && nowMs - samples_[1].ms >= kHoldMs)
                samples_.pop_front();
            const double elapsed = nowMs - samples_.front().ms;
            if (elapsed < kHoldMs)
                return false;
            const uint32_t done = frame - samples_.front().frame;
            return static_cast<double>(done) * frameMs * 100.0 + kPaceEps >= static_cast<double>(kMinPacePct) * elapsed;
        }

    private:
        struct Sample
        {
            uint32_t frame = 0;
            double ms = 0.0;
        };
        std::deque<Sample> samples_;
    };

    // Decides when a promoted stream-first joiner's held music may load. Its download would fill the line the joiner's inputs and the
    // fight's frames need while it gets level with the fight, so it waits until the game is level (at most kMaxBehind sealed frames it has
    // not run, while it runs the game) and the round trip is back near the lowest one measured (rttNearBase), both for kLevelMs in a row;
    // kCapMs after the first promotion it loads whatever the line does, so the music always comes.
    class MusicReleaseWatch
    {
    public:
        enum class Release { Hold, Level, Cap };
        static constexpr uint32_t kMaxBehind = 3u;
        static constexpr double kLevelMs = 2000.0;
        static constexpr double kCapMs = 30000.0;
        static constexpr double kRttFactor = 1.5;
        static constexpr uint32_t kRttSlackMs = 30u;

        // Whether a round trip of `rttMs` is near the base: within max(kRttFactor x base, base + kRttSlackMs); any is, with no base yet
        static bool rttNearBase(uint32_t rttMs, uint32_t baseMs)
        {
            if (baseMs == 0u)
                return true;
            const double bound = std::max(kRttFactor * baseMs, static_cast<double>(baseMs + kRttSlackMs));
            return rttMs <= bound;
        }

        // A round trip measured (0: none yet); the base is the lowest
        void sampleRtt(uint32_t rttMs)
        {
            if (rttMs != 0u && (base_ == 0u || rttMs < base_))
                base_ = rttMs;
        }
        uint32_t baseRtt() const { return base_; }

        // The joiner runs the game from now on; the cap counts from the first call
        void promoted(double nowMs)
        {
            if (!promoted_)
                promotedAt_ = nowMs;
            promoted_ = true;
            levelSince_ = -1.0;
        }

        // One game boundary: `playing` whether it runs the game (not demoted), `behind` the sealed frames it has not run, `rttMs` its
        // round trip now; `levelMs` how long it must stay level (kLevelMs but in tests)
        Release update(double nowMs, bool playing, uint32_t behind, uint32_t rttMs, double levelMs = kLevelMs)
        {
            if (!promoted_)
                return Release::Hold;
            if (nowMs - promotedAt_ >= kCapMs)
                return Release::Cap;
            if (!playing || behind > kMaxBehind || !rttNearBase(rttMs, base_))
            {
                levelSince_ = -1.0;
                return Release::Hold;
            }
            if (levelSince_ < 0.0)
                levelSince_ = nowMs;
            return nowMs - levelSince_ >= levelMs ? Release::Level : Release::Hold;
        }

    private:
        uint32_t base_ = 0u;
        bool promoted_ = false;
        double promotedAt_ = 0.0;
        double levelSince_ = -1.0;
    };

    // Tracks a sent Promote after switching from stream to game: if the server keeps sending stream frames past kGraceMs
    // (so Promote was ignored), retries Promote up to kMaxRetries times; clears once no stream frame arrives for kQuietMs.
    class PromoteRetry
    {
    public:
        enum class Action { None, Resend, Exhausted };
        static constexpr double kGraceMs = 1500.0;
        static constexpr double kRetryEveryMs = 1500.0;
        static constexpr double kQuietMs = 5000.0;
        static constexpr unsigned kMaxRetries = 3u;

        void arm(double nowMs)
        {
            active_ = true;
            lastSentMs_ = nowMs;
            lastSceneMs_ = nowMs;
            retries_ = 0u;
        }
        void disarm() { active_ = false; }
        bool active() const { return active_; }
        unsigned retries() const { return retries_; }

        Action poll(bool sawScene, double nowMs)
        {
            if (!active_)
                return Action::None;
            if (sawScene)
            {
                lastSceneMs_ = nowMs;
                const double wait = retries_ == 0u ? kGraceMs : kRetryEveryMs;
                if (nowMs - lastSentMs_ >= wait)
                {
                    if (retries_ >= kMaxRetries)
                    {
                        active_ = false;
                        return Action::Exhausted;
                    }
                    ++retries_;
                    lastSentMs_ = nowMs;
                    return Action::Resend;
                }
                return Action::None;
            }
            if (nowMs - lastSceneMs_ >= kQuietMs)
                active_ = false;
            return Action::None;
        }

        // Runtime step shared by wotm_dropin.inc and unit tests: checks for a stream frame on `client`, resends Promote on Resend,
        // and returns Exhausted when the caller must fall back to stayThin.
        template <class Client>
        Action step(Client &client, uint32_t frame, double nowMs)
        {
            if (!active_)
                return Action::None;
            std::vector<uint8_t> scene;
            uint32_t sf = 0;
            uint8_t ss = 0;
            const bool saw = client.takeScene(sf, scene, &ss);
            const Action act = poll(saw, nowMs);
            if (act == Action::Resend)
                client.promote(frame);
            return act;
        }

    private:
        bool active_ = false;
        double lastSentMs_ = 0.0;
        double lastSceneMs_ = 0.0;
        unsigned retries_ = 0u;
    };
}
