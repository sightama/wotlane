// ABOUTME: Stream-first join promotion gate (tier 1 step 6): decides when a background game has caught up to the sealed frames
// ABOUTME: and held at least 95% of the fight's frame rate for 2 s continuously, so the seat can switch from the copy's stream to it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>

namespace wotm_net
{
    // Visibility and ownership predicates for thin and stream-first clients:
    // - thinActive: true while drawing the copy's stream for any thin client (plain thin spectator/player, or stream-first before promotion).
    // - streamFirstHidden: true only for a stream-first joiner whose stream has started and has not yet promoted (flag off -> always false).
    struct ThinMode
    {
        static constexpr bool thinActive(bool thin, bool promoted) { return thin && !promoted; }
        static constexpr bool streamFirstHidden(bool streamFirst, bool streamStarted, bool promoted)
        {
            return streamFirst && streamStarted && !promoted;
        }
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

    private:
        bool active_ = false;
        double lastSentMs_ = 0.0;
        double lastSceneMs_ = 0.0;
        unsigned retries_ = 0u;
    };
}
