// ABOUTME: Presentation-only 20% speed-up queue after stream-first promotion (tier 1 step 6 a2-2): buffers game frames while holding
// ABOUTME: so promotion starts at the frame after the last stream frame drawn and gains the lag by skipping one presented frame in five.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <utility>
#include <vector>

namespace wotm::speedup
{
    // Compact particle RAM ranges stored per buffered speed-up frame (~30-80 KB) instead of holding a 32 MB Particles::shadowRam
    // pool buffer across the 48-frame buffer (whose pool only has 6 slots shared with thin stream playback).
    struct FxRange
    {
        uint32_t at = 0u;
        std::vector<uint8_t> bytes;
    };

    struct CompactFx
    {
        std::vector<FxRange> ranges;
        float prevMats[4 * 16] = {};
        bool hasPrevMats = false;

        bool empty() const { return ranges.empty(); }

        size_t bytes() const
        {
            size_t total = 0;
            for (const FxRange &r : ranges)
                total += r.bytes.size();
            return total;
        }

        void add(const uint8_t *ram, size_t ramSize, uint32_t at, uint32_t len)
        {
            if (!ram || at >= ramSize || len == 0u)
                return;
            const size_t n = std::min<size_t>(len, ramSize - at);
            FxRange r;
            r.at = at;
            r.bytes.assign(ram + at, ram + at + n);
            ranges.push_back(std::move(r));
        }

        void setPrevMats(const float *mats)
        {
            if (!mats)
            {
                hasPrevMats = false;
                return;
            }
            std::memcpy(prevMats, mats, sizeof prevMats);
            hasPrevMats = true;
        }

        void unpack(uint8_t *dst, size_t dstSize) const
        {
            if (!dst)
                return;
            for (const FxRange &r : ranges)
            {
                if (r.at >= dstSize || r.bytes.empty())
                    continue;
                const size_t n = std::min<size_t>(r.bytes.size(), dstSize - r.at);
                std::memcpy(dst + r.at, r.bytes.data(), n);
            }
        }
    };

    // Presentation queue for the stream-first switch: holds recent game snapshots during Holding, drops those already shown by the
    // copy's stream at promotion, and drains the remaining lag by skipping one queued frame out of every kSkipPeriod presented frames
    // (1 in 5 = 20% faster presentation, never changing the game simulation). If the game is slightly behind the last stream frame at
    // promotion, holds the last stream frame on screen until the live game passes it rather than stepping backwards.
    template <class T> class Queue
    {
    public:
        enum class Step { Inactive, Hold, Present };

        static constexpr uint32_t kSkipPeriod = 5u;
        static constexpr size_t kMaxBuffered = 16u;       // covers typical stream lag (up to 16 frames; larger lag starts with a forward cut of the excess)
        static constexpr uint32_t kMaxFrameGap = 192u;    // same round guard (covers g_frame steps up to 4)
        static constexpr uint32_t kMaxHoldFrames = 30u;   // safety cap when waiting for live g_frame to pass lastStreamG

        struct Stats
        {
            size_t initialLag = 0;
            uint32_t presented = 0;
            uint32_t skipped = 0;
            uint32_t held = 0;
            uint32_t firstG = 0;
            uint32_t liveG = 0;
        };

        void clear()
        {
            queue_.clear();
            active_ = false;
            waitPast_ = false;
            waitPastG_ = 0u;
            step_ = 0u;
            stats_ = {};
        }

        bool active() const { return active_; }
        bool waitingPast() const { return waitPast_; }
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

        // Starts the 20% presentation speed-up at promotion from the first buffered frame strictly past `lastStreamG`, or enters
        // wait-past mode if the game is slightly behind `lastStreamG` in the same round.
        // Returns true if presentation stays managed (draining or waiting past stream); false if already at live.
        bool start(bool haveStreamG, uint32_t lastStreamG)
        {
            active_ = false;
            waitPast_ = false;
            waitPastG_ = 0u;
            step_ = 0u;
            stats_ = {};
            if (!haveStreamG || queue_.empty())
            {
                queue_.clear();
                return false;
            }
            const uint32_t backG = queue_.back().g;
            if (backG < lastStreamG)
            {
                queue_.clear();
                if (lastStreamG - backG <= kMaxFrameGap)
                {
                    active_ = true;
                    waitPast_ = true;
                    waitPastG_ = lastStreamG;
                    stats_.liveG = backG;
                    return true;
                }
                return false;
            }
            if (backG == lastStreamG || backG - lastStreamG > kMaxFrameGap)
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

        // Feeds the newly captured live game frame while active() is true:
        // - Step::Inactive: not active, caller should publish liveFrame directly.
        // - Step::Hold: game has not passed lastStreamG yet; caller should keep the last stream frame on screen.
        // - Step::Present: `out` holds the frame to present now (sets `*finished = true` when caught up to live).
        Step pushAndTake(uint32_t g, T liveFrame, T &out, bool *finished = nullptr)
        {
            if (finished)
                *finished = false;
            if (!active_)
                return Step::Inactive;
            if (waitPast_)
            {
                const bool roundWrap = g < waitPastG_ && (waitPastG_ - g > kMaxFrameGap);
                if (g > waitPastG_ || roundWrap || stats_.held >= kMaxHoldFrames)
                {
                    out = std::move(liveFrame);
                    active_ = false;
                    waitPast_ = false;
                    ++stats_.presented;
                    if (finished)
                        *finished = true;
                    return Step::Present;
                }
                ++stats_.held;
                return Step::Hold;
            }
            if (!queue_.empty() && g < queue_.back().g)
            {
                // round reset mid-speed-up: flush stale frames and present the new round's live frame immediately
                queue_.clear();
                out = std::move(liveFrame);
                active_ = false;
                if (finished)
                    *finished = true;
                return Step::Present;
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
            return Step::Present;
        }

    private:
        struct Entry
        {
            uint32_t g = 0u;
            T frame;
        };
        std::deque<Entry> queue_;
        bool active_ = false;
        bool waitPast_ = false;
        uint32_t waitPastG_ = 0u;
        uint32_t step_ = 0u;
        Stats stats_;
    };
}
