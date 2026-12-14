// ABOUTME: Stream-first join promotion gate (tier 1 step 6): decides when a background game has caught up to the sealed frames
// ABOUTME: and held at least 95% of the fight's frame rate for 2 s continuously, so the seat can switch from the copy's stream to it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>

namespace wotm_net
{
    // Tracks a stream-first joiner's game boundaries (frame, sealed, rollback window, wall time) and returns true once the game
    // stays within its window of the sealed frames at >= kMinPace of the fight's frame rate for kHoldMs continuously.
    class PromoteWatch
    {
    public:
        static constexpr double kHoldMs = 2000.0;
        static constexpr double kMinPace = 0.95;
        static constexpr uint32_t kMaxBehind = 4u;       // sealed - frame allowed (sealed == frame + 1 is at the newest sealed frame)
        static constexpr uint32_t kMaxAheadSlack = 2u;   // small slack past sealed + window when a rollback window steps down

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
        // without interruption and advanced at least kMinPace * (elapsed / frameMs) frames.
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
            return static_cast<double>(done) * frameMs >= kMinPace * elapsed;
        }

    private:
        struct Sample
        {
            uint32_t frame = 0;
            double ms = 0.0;
        };
        std::deque<Sample> samples_;
    };
}
