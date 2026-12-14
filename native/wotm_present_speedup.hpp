// ABOUTME: Presentation-only 20% speed-up queue after stream-first promotion (tier 1 step 6 a2-2): buffers game frames while holding
// ABOUTME: so promotion starts at the frame after the last stream frame drawn and gains the lag by skipping one presented frame in five.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace wotm::speedup
{
    // Presentation queue for the stream-first switch: holds recent game snapshots during Holding, drops those already shown by the
    // copy's stream at promotion, and drains the remaining lag by skipping one queued frame out of every kSkipPeriod presented frames
    // (1 in 5 = 20% faster presentation, never changing the game simulation).
    template <class T> class Queue
    {
    public:
        static constexpr uint32_t kSkipPeriod = 5u;
        static constexpr size_t kMaxBuffered = 48u;
        static constexpr uint32_t kMaxFrameGap = 192u;   // same round guard (covers g_frame steps up to 4)

        struct Stats
        {
            size_t initialLag = 0;
            uint32_t presented = 0;
            uint32_t skipped = 0;
            uint32_t firstG = 0;
            uint32_t liveG = 0;
        };

        void clear()
        {
            queue_.clear();
            active_ = false;
            step_ = 0u;
            stats_ = {};
        }

        bool active() const { return active_; }
        size_t buffered() const { return queue_.size(); }
        const Stats &stats() const { return stats_; }

        // Buffers one captured game frame (tagged with its guest g_frame) while Holding before promotion.
        void buffer(uint32_t g, T frame)
        {
            if (!queue_.empty())
            {
                if (g < queue_.back().g)
                    queue_.clear();   // round reset: drop frames from the previous round
                else if (g == queue_.back().g)
                {
                    queue_.back().frame = std::move(frame);
                    return;
                }
            }
            queue_.push_back({g, std::move(frame)});
            while (queue_.size() > kMaxBuffered)
                queue_.pop_front();
        }

        // Starts the 20% presentation speed-up at promotion from the first buffered frame strictly past `lastStreamG`.
        // Returns true if a backlog remains to drain; false if already at live (or no matching frames), leaving the queue empty.
        bool start(bool haveStreamG, uint32_t lastStreamG)
        {
            active_ = false;
            step_ = 0u;
            stats_ = {};
            if (!haveStreamG || queue_.empty())
            {
                queue_.clear();
                return false;
            }
            const uint32_t backG = queue_.back().g;
            if (backG <= lastStreamG || backG - lastStreamG > kMaxFrameGap)
            {
                queue_.clear();
                return false;
            }
            while (!queue_.empty() && queue_.front().g <= lastStreamG)
                queue_.pop_front();
            if (queue_.empty())
                return false;
            active_ = true;
            stats_.initialLag = queue_.size();
            stats_.firstG = queue_.front().g;
            stats_.liveG = backG;
            return true;
        }

        // Feeds the newly captured live game frame while active() is true and pops the frame to present now into `out`.
        // Skips one queued frame on every kSkipPeriod-th presented frame until the queue catches up to live.
        // Returns true if `out` was filled (speed-up handled this frame); false if not active.
        bool pushAndTake(uint32_t g, T liveFrame, T &out, bool *finished = nullptr)
        {
            if (finished)
                *finished = false;
            if (!active_)
                return false;
            if (!queue_.empty() && g < queue_.back().g)
            {
                // round reset mid-speed-up: flush stale frames and present the new round's live frame immediately
                queue_.clear();
                out = std::move(liveFrame);
                active_ = false;
                if (finished)
                    *finished = true;
                return true;
            }
            if (!queue_.empty() && g == queue_.back().g)
                queue_.back().frame = std::move(liveFrame);
            else
                queue_.push_back({g, std::move(liveFrame)});
            if (queue_.size() >= 2u && (step_ % kSkipPeriod) == (kSkipPeriod - 1u))
            {
                queue_.pop_front();
                ++stats_.skipped;
            }
            out = std::move(queue_.front().frame);
            queue_.pop_front();
            ++step_;
            ++stats_.presented;
            if (queue_.empty())
            {
                active_ = false;
                if (finished)
                    *finished = true;
            }
            return true;
        }

    private:
        struct Entry
        {
            uint32_t g = 0u;
            T frame;
        };
        std::deque<Entry> queue_;
        bool active_ = false;
        uint32_t step_ = 0u;
        Stats stats_;
    };
}
