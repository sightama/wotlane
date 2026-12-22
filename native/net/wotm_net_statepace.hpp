// ABOUTME: Paces a saved state on a connection that also carries inputs: a part goes out only while the state's bytes the other side
// ABOUTME: has not confirmed fit a window, which grows while parts cross without queueing and shrinks when they queue (#590).
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace wotm_net
{
    // A part counts as arrived once the other side confirms a mark sent after it on the same ordered connection (for a donor: the
    // server acknowledging an own input frame first sent after the part). Each confirmation times the part's crossing: the fastest
    // one seen is the link without a queue, and a part slower than that by more than kQueueTarget crossed behind a queue. So the
    // state never stands more than about kQueueTarget (plus one part) ahead of what is sent after it, and the window still grows
    // until the link is full
    class StatePacer
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr size_t kPartBytes = 32u * 1024u;   // proto::kSnapshotPartBytes: what one part carries at most
        static constexpr size_t kMinWindow = 2u * kPartBytes, kMaxWindow = 8u * 1024u * 1024u;
        static constexpr std::chrono::milliseconds kQueueTarget{40};
        // nothing confirmed for this long (a game that stopped sending inputs, or marks that never come): the parts on their way
        // count as arrived, so the state still goes, at kMinWindow per this long at worst
        static constexpr std::chrono::milliseconds kStallAfter{1000};

        // a new state to send: what was still waiting of an earlier one goes; the window starts small again
        void start(std::vector<std::vector<uint8_t>> parts)
        {
            parts_.assign(std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
            flight_.clear();
            inFlight_ = 0;
            window_ = kMinWindow;
            fastest_ = Clock::duration::max();
            lastShrink_ = {};
        }

        bool done() const { return parts_.empty(); }
        size_t window() const { return window_; }

        // the other side has every mark before `mark` (for a donor: the server's ack of its own inputs)
        void confirm(uint32_t mark, Clock::time_point now)
        {
            while (!flight_.empty() && flight_.front().mark < mark)
            {
                const Part &p = flight_.front();
                const Clock::duration took = now - p.sentAt;
                fastest_ = std::min(fastest_, took);
                if (took <= fastest_ + kQueueTarget)
                    window_ = std::min(kMaxWindow, window_ + p.bytes);
                else if (now - lastShrink_ >= fastest_ + kQueueTarget)   // once per crossing: the parts behind it queued for the same reason
                {
                    window_ = std::max(kMinWindow, window_ * 3 / 4);
                    lastShrink_ = now;
                }
                inFlight_ -= p.bytes;
                flight_.pop_front();
            }
        }

        // the next part to send now, if the window has room; `mark` is the first mark that will be sent only after it
        bool next(uint32_t mark, Clock::time_point now, std::vector<uint8_t> &part)
        {
            if (parts_.empty())
                return false;
            if (!flight_.empty() && now - flight_.front().sentAt >= kStallAfter)
                flight_.clear(), inFlight_ = 0;
            if (!flight_.empty() && inFlight_ + parts_.front().size() > window_)
                return false;
            part = std::move(parts_.front());
            parts_.pop_front();
            flight_.push_back({part.size(), mark, now});
            inFlight_ += part.size();
            return true;
        }

    private:
        struct Part
        {
            size_t bytes;
            uint32_t mark;
            Clock::time_point sentAt;
        };
        std::deque<std::vector<uint8_t>> parts_;
        std::deque<Part> flight_;
        size_t inFlight_ = 0, window_ = kMinWindow;
        Clock::duration fastest_ = Clock::duration::max();
        Clock::time_point lastShrink_{};
    };
}
