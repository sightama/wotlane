// ABOUTME: Paces a saved state on a connection that also carries inputs: a part goes out only while the state's bytes the other side
// ABOUTME: has not confirmed fit a window, sized from the measured delivery rate once the inputs show a queue (#590).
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
    // as arrived once a mark sent after it on the same ordered connection is confirmed. Until the inputs first show a queue (their
    // crossings, from send to confirmation, slower than the least seen by more than kQueueTarget, kGrowGuard in a row) the window
    // doubles each round trip. From then on it is the delivery rate (the most confirmed bytes per second over any kRateSpan of the last
    // kRateMemory) times the pipe (the least time a part took from its send to its confirmation) plus kAnswerPeriod (the wait for the
    // confirming answer, which the least time may have missed) plus kQueueTarget: a full pipe and about kQueueTarget of state queued
    // ahead of an input, at any rate and round trip
    class StatePacer
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr size_t kPartBytes = 32u * 1024u;   // proto::kSnapshotPartBytes: what one part carries at most
        static constexpr size_t kMinWindow = 16u * 1024u, kMaxWindow = 8u * 1024u * 1024u;   // the least: two paced parts (8 KiB)
        static constexpr std::chrono::milliseconds kQueueTarget{30};
        // a part waits for the input after it, and that input for the other side's next answer (the server seals a world fight's frame
        // every 33 ms): one such period on top of the pipe keeps the window from shrinking while the link has room
        static constexpr std::chrono::milliseconds kAnswerPeriod{33};
        static constexpr size_t kRecent = 3, kGrowGuard = 2;   // crossings in a row for the queue-free baseline, and to see a queue
        static constexpr std::chrono::milliseconds kRateSpan{100}, kRateMemory{1000};
        static constexpr double kPaceGain = 1.25;   // parts go out at this many times the measured rate
        static constexpr double kStartGain = 2.0;   // and at this many while the window still doubles (a burst would look like a full link)
        // nothing confirmed for this long (a game that stopped sending inputs, or marks that never come): the parts on their way
        // count as arrived and the window starts over, so the state still goes, at kMinWindow per this long at worst
        static constexpr std::chrono::milliseconds kStallAfter{1000};

        // a new state to send: what was still waiting of an earlier one goes; the window starts over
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
            restart();
            lastInputEnd_ = lastConfirmed_ = 0;   // a new match counts its marks from its start again
        }

        bool done() const { return parts_.empty(); }
        size_t window() const { return window_; }

        // an input went out carrying the marks before `end` (timed only while the state is being sent, and only one that carries a mark
        // for the first time: a resend, or one whose marks are confirmed already, would be confirmed by an earlier answer, and a crossing
        // timed short would hide a queue)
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
                pipe_ = std::min(pipe_, now - flight_.front().sentAt);
                flight_.pop_front();
            }
            if (arrived > 0)
                noteDelivered(arrived, now);
            bool queued = false;
            while (!inputs_.empty() && inputs_.front().end <= mark)
            {
                const Clock::duration took = now - inputs_.front().sentAt;
                inputs_.pop_front();
                // the other side confirms when it next answers (for a donor: when the server seals a frame), which adds up to a period
                // to any one crossing: the baseline is the least of kRecent in a row, and a queue is kGrowGuard in a row above it
                last3_.push_back(took);
                if (last3_.size() > kRecent)
                    last3_.pop_front();
                if (last3_.size() == kRecent)
                    base_ = std::min(base_, *std::min_element(last3_.begin(), last3_.end()));
                latest_.push_back(took);
                if (latest_.size() > kGrowGuard)
                    latest_.pop_front();
                if (base_ != Clock::duration::max() && latest_.size() == kGrowGuard &&
                    *std::min_element(latest_.begin(), latest_.end()) > base_ + kQueueTarget)
                    queued = true;
            }
            if (growing_ && queued)
                growing_ = false;
            if (growing_)
                window_ = std::min(kMaxWindow, window_ + arrived);
            else if (rate_ > 0.0 && pipe_ != Clock::duration::max())
            {
                const double seconds = std::chrono::duration<double>(pipe_ + kAnswerPeriod + kQueueTarget).count();
                window_ = std::clamp(static_cast<size_t>(rate_ * seconds), kMinWindow, kMaxWindow);
            }
        }

        // the next part to send now, if the window has room; `mark` is the first mark that will be sent only after it
        bool next(uint32_t mark, Clock::time_point now, std::vector<uint8_t> &part)
        {
            if (parts_.empty())
                return false;
            if (!flight_.empty() && now - flight_.front().sentAt >= kStallAfter)
                restart();
            if (inFlight_ >= window_)   // a part goes while the window has room left (an encoded part is a little over its bytes)
                return false;
            // once the rate is measured, the parts go spread at kPaceGain times it, not a window at once: a burst would queue at the
            // link and then leave it idle until the next answer; the gain above 1 keeps finding more of the link
            if (rate_ > 0.0)
            {
                const double gain = growing_ ? kStartGain : kPaceGain;
                const double allowed = paceCredit_ + rate_ * gain * std::chrono::duration<double>(now - lastPaced_).count();
                paceCredit_ = std::min(allowed, static_cast<double>(kMinWindow));   // an idle spell saves up two parts at most
                lastPaced_ = now;
                if (paceCredit_ < static_cast<double>(parts_.front().size()))
                    return false;
                paceCredit_ -= static_cast<double>(parts_.front().size());
            }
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
        struct Delivered
        {
            Clock::time_point at;
            uint64_t total;
        };

        // everything measured starts over (a new state, or a stall: nothing says the link took more), the marks seen so far stay
        void restart()
        {
            flight_.clear();
            inputs_.clear();
            last3_.clear(), latest_.clear();
            history_.clear(), rates_.clear();
            inFlight_ = 0;
            window_ = kMinWindow;
            growing_ = true;
            base_ = pipe_ = Clock::duration::max();
            rate_ = 0.0;
            delivered_ = 0;
            paceCredit_ = 0.0, lastPaced_ = {};
        }

        // the bytes confirmed now: a rate sample over the newest stretch of at least kRateSpan, and the most of those in kRateMemory
        void noteDelivered(size_t bytes, Clock::time_point now)
        {
            delivered_ += bytes;
            history_.push_back({now, delivered_});
            while (history_.size() > 1 && now - history_[1].at >= kRateMemory)
                history_.pop_front();
            const Delivered *from = nullptr;
            for (const Delivered &d : history_)
                if (now - d.at >= kRateSpan)
                    from = &d;
            if (from)
                rates_.push_back({now, static_cast<double>(delivered_ - from->total) / std::chrono::duration<double>(now - from->at).count()});
            while (!rates_.empty() && now - rates_.front().first >= kRateMemory)
                rates_.pop_front();
            rate_ = 0.0;
            for (const auto &r : rates_)
                rate_ = std::max(rate_, r.second);
        }

        std::deque<std::vector<uint8_t>> parts_;
        std::deque<Part> flight_;
        std::deque<Input> inputs_;
        std::deque<Clock::duration> last3_;    // the last kRecent crossings
        std::deque<Clock::duration> latest_;   // the last kGrowGuard crossings
        std::deque<Delivered> history_;        // confirmed bytes so far, by when, over the last kRateMemory
        std::deque<std::pair<Clock::time_point, double>> rates_;   // delivery rate samples (bytes per second) over the last kRateMemory
        size_t inFlight_ = 0, window_ = kMinWindow;
        bool growing_ = true;   // no queue seen yet: the window doubles each round trip
        Clock::duration base_ = Clock::duration::max();   // an input's crossing without a queue (max: not known yet)
        Clock::duration pipe_ = Clock::duration::max();   // the least time from a part's send to its confirmation
        double rate_ = 0.0;
        double paceCredit_ = 0.0;           // bytes the pacing allows now
        Clock::time_point lastPaced_{};
        uint64_t delivered_ = 0;
        uint32_t lastInputEnd_ = 0, lastConfirmed_ = 0;   // the newest input timed, and the newest mark confirmed
    };
}
