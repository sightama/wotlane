// ABOUTME: Paces a saved state on a connection that also carries inputs: a part goes out only while the state's bytes the other side
// ABOUTME: has not confirmed fit a window, which grows while inputs cross without queueing and shrinks when they queue (#590).
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace wotm_net
{
    // Marks are what the other side confirms in order (for a donor: its own input frames, which the server acknowledges). A part counts
    // as arrived once a mark sent after it on the same ordered connection is confirmed. The inputs themselves are timed, from their
    // send to their confirmation: the least crossing seen (of kRecent in a row) is the link without a queue, and crossings slower than
    // that by more than kQueueTarget waited behind the state. The window grows while the inputs cross fast and shrinks when they wait,
    // so an input never waits behind much more than kQueueTarget of the state (plus one part: the sender keeps its parts small), and
    // the window still grows until the link is full
    class StatePacer
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr size_t kPartBytes = 32u * 1024u;   // proto::kSnapshotPartBytes: what one part carries at most
        static constexpr size_t kMinWindow = 2u * kPartBytes, kMaxWindow = 8u * 1024u * 1024u;
        static constexpr std::chrono::milliseconds kQueueTarget{30};
        static constexpr size_t kRecent = 3, kGrowGuard = 2;   // inputs judged together to shrink, and to stop growing (confirm)
        // nothing confirmed for this long (a game that stopped sending inputs, or marks that never come): the parts on their way
        // count as arrived and the window starts small again, so the state still goes, at kMinWindow per this long at worst
        static constexpr std::chrono::milliseconds kStallAfter{1000};

        // a new state to send: what was still waiting of an earlier one goes; the window starts small again
        void start(std::vector<std::vector<uint8_t>> parts)
        {
            clear();
            parts_.assign(std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
        }

        // one more part behind the ones waiting (a state still arriving while it goes out), without starting the window again
        void append(std::vector<uint8_t> part) { parts_.push_back(std::move(part)); }

        // nothing to send (a new ask, whose state comes later, or a new match): the parts still waiting go
        void clear()
        {
            parts_.clear();
            flight_.clear();
            inputs_.clear();
            recent_.clear(), latest_.clear();
            inFlight_ = 0;
            window_ = kMinWindow;
            base_ = Clock::duration::max();
            last3_.clear();
            shrunk_ = false;
            judgeFrom_ = {};
            lastInputEnd_ = lastConfirmed_ = 0;   // a new match counts its marks from its start again
        }

        bool done() const { return parts_.empty(); }
        size_t window() const { return window_; }

        // an input went out carrying the marks before `end` (timed only while the state is being sent, and only one that carries a mark
        // for the first time: a resend, or one whose marks are confirmed already, would be confirmed by an earlier answer, and a crossing
        // timed short would hold the window small on a link with any round trip)
        void inputSent(uint32_t end, Clock::time_point now)
        {
            if (end <= lastInputEnd_ || end <= lastConfirmed_)
                return;
            lastInputEnd_ = end;
            if (!parts_.empty() || !flight_.empty())
                inputs_.push_back({end, now});
        }

        // the other side has every mark before `mark`
        void confirm(uint32_t mark, Clock::time_point now)
        {
            lastConfirmed_ = std::max(lastConfirmed_, mark);
            size_t arrived = 0;
            while (!flight_.empty() && flight_.front().mark < mark)
            {
                arrived += flight_.front().bytes;
                inFlight_ -= flight_.front().bytes;
                flight_.pop_front();
            }
            bool waited = false, shrink = false;
            Clock::duration share{};   // the queue's share of the crossings that shrank the window
            while (!inputs_.empty() && inputs_.front().end <= mark)
            {
                const Input &in = inputs_.front();
                const Clock::duration took = now - in.sentAt;
                // the link without a queue: the least, over time, of the least of kRecent crossings in a row (one crossing alone may
                // have been answered at once, faster than the link ever is with the answers' own period)
                last3_.push_back(took);
                if (last3_.size() > kRecent)
                    last3_.pop_front();
                if (last3_.size() == kRecent)
                    base_ = std::min(base_, *std::min_element(last3_.begin(), last3_.end()));
                const bool known = base_ != Clock::duration::max();
                // the other side confirms when it next answers (for a donor: when the server seals a frame), which adds up to a period
                // to any one crossing, so no single one decides. The window stops growing while the last kGrowGuard were all slow, and
                // shrinks only when kRecent in a row were, which is the queue's own share. Once per queue: the queue a shrink answered
                // still drains after it at the link's rate, so only inputs sent once it could have drained count toward another
                latest_.push_back(took);
                if (latest_.size() > kGrowGuard)
                    latest_.pop_front();
                waited = waited || (known && *std::min_element(latest_.begin(), latest_.end()) > base_ + kQueueTarget);
                if (!shrunk_ || in.sentAt >= judgeFrom_)
                {
                    recent_.push_back(took);
                    if (recent_.size() > kRecent)
                        recent_.pop_front();
                    if (const Clock::duration least = *std::min_element(recent_.begin(), recent_.end());
                        known && recent_.size() == kRecent && least > base_ + kQueueTarget)
                        shrink = true, share = least - base_;
                }
                inputs_.pop_front();
            }
            if (shrink)
            {
                window_ = std::max(kMinWindow, window_ * 3 / 4);
                shrunk_ = true;
                judgeFrom_ = now + share;
                recent_.clear(), latest_.clear();
            }
            else if (!waited)
                window_ = std::min(kMaxWindow, window_ + arrived);
        }

        // the next part to send now, if the window has room; `mark` is the first mark that will be sent only after it
        bool next(uint32_t mark, Clock::time_point now, std::vector<uint8_t> &part)
        {
            if (parts_.empty())
                return false;
            if (!flight_.empty() && now - flight_.front().sentAt >= kStallAfter)
                flight_.clear(), inputs_.clear(), recent_.clear(), latest_.clear(), last3_.clear(), inFlight_ = 0, window_ = kMinWindow;
            if (inFlight_ >= window_)   // a part goes while the window has room left (an encoded part is a little over kPartBytes)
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
        struct Input
        {
            uint32_t end;
            Clock::time_point sentAt;
        };
        std::deque<std::vector<uint8_t>> parts_;
        std::deque<Part> flight_;
        std::deque<Input> inputs_;
        std::deque<Clock::duration> recent_;   // the last kRecent inputs' crossings since the last shrink
        std::deque<Clock::duration> latest_;   // the last kGrowGuard inputs' crossings
        size_t inFlight_ = 0, window_ = kMinWindow;
        Clock::duration base_ = Clock::duration::max();   // the crossing without a queue (max: not known yet)
        std::deque<Clock::duration> last3_;               // the last kRecent crossings, all of them
        bool shrunk_ = false;
        uint32_t lastInputEnd_ = 0, lastConfirmed_ = 0;   // the newest input timed, and the newest mark confirmed
        Clock::time_point judgeFrom_{};   // after a shrink: inputs sent from then on count toward the next (its queue has drained)
    };
}
