// ABOUTME: The server clock (docs/investigacoes/2026-12-06/server-clock): a seat's proposed inputs and the rule a frame is sealed by
// ABOUTME: (on time, late and merged, missing and repeated), the delay a member is advised from its own path, and its measured slack.
#pragma once

#include "wotm_lockstep.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <vector>

namespace wotm_net::clock
{
    // Inputs merged into the one frame they land on: a button pressed in any of them is pressed (buttons are active low: the AND of the
    // words), so a tap is never lost; the mouse motion summed, so none is lost; the sticks and camera settings of the newest
    inline PadState merge(const std::vector<PadState> &in)
    {
        if (in.empty())
            return PadState{};
        PadState out = in.back();
        int mx = 0, my = 0;
        for (const PadState &s : in)
        {
            out.buttons = static_cast<uint16_t>(out.buttons & s.buttons);
            mx += s.mouseX, my += s.mouseY;
        }
        out.mouseX = static_cast<int16_t>(std::clamp(mx, -32768, 32767));
        out.mouseY = static_cast<int16_t>(std::clamp(my, -32768, 32767));
        return out;
    }

    // A seat's proposals: the inputs its member sent, each for the frame it proposed (its sample frame plus its delay), until the frame
    // that uses them is sealed. A proposal still here when a later frame is sealed came late: it lands on that frame, merged
    class Proposals
    {
    public:
        // the first frame this seat may propose: the end of the neutral start frames, or a joiner's takeover frame
        void startAt(uint32_t frame)
        {
            next_ = std::max(next_, frame);
            pending_.erase(pending_.begin(), pending_.lower_bound(frame));
        }
        // the first frame not received yet (what the member is told it may stop resending: Inputs.ackOwn)
        uint32_t next() const { return next_; }
        bool empty() const { return pending_.empty(); }

        // a run of proposals from frame `first` (a member resends what was not acknowledged, so a run may start before next()); frames
        // from `limit` on are refused (the lead a member may propose ahead of the sealed frames). Returns how many were new
        size_t add(uint32_t first, const std::vector<PadState> &states, uint32_t limit)
        {
            if (first > next_)   // a gap: the member resends from what it was told, so this is not a stream it can make
                return 0;
            size_t added = 0;
            for (size_t k = 0; k < states.size(); ++k)
            {
                const uint32_t f = first + static_cast<uint32_t>(k);
                if (f < next_)
                    continue;
                if (f >= limit)
                    break;
                pending_[f] = states[k];
                next_ = f + 1u;
                ++added;
            }
            return added;
        }

        // the seat's input for the frame being sealed: its proposals for that frame and any earlier one (late), merged; with none, the
        // previous sealed input again with no mouse motion (what every PC predicts)
        PadState seal(uint32_t frame, const PadState &previous)
        {
            const auto end = pending_.upper_bound(frame);
            if (end == pending_.begin())
            {
                PadState repeat = previous;
                repeat.mouseX = repeat.mouseY = 0;
                return repeat;
            }
            std::vector<PadState> in;
            for (auto it = pending_.begin(); it != end; ++it)
                in.push_back(it->second);
            pending_.erase(pending_.begin(), end);
            return merge(in);
        }

    private:
        uint32_t next_ = 0;
        std::map<uint32_t, PadState> pending_;
    };

    // the margin a proposal needs over the round trip: the member's frame and send loop, the server's poll
    constexpr double kMarginMs = 5.0;
    constexpr uint32_t kMaxDelayFrames = 15;
    // the frames of lateness a member's delay may take on for what its round trip does not show (Slack, DelayAdvice)
    constexpr uint32_t kMaxSlackFrames = 2;

    // Whether a member's game keeps the sealed frames' pace, from its clock lag: the frames its game trails the sealed ones, by its
    // proposals (Server::reach). Its proposals are slack only while it does. A game behind (its lag past its delay plus its window: a
    // slow stage load, a hitch, a background tab) or slipping behind (the least lag of its last kRecent a frame or more above the least
    // of the kRecent a kSpan before, or the oldest kRecent of a younger history from a second on: a game just under real time, from the
    // fight's first seconds) makes late proposals that no delay brings in time. A path's jitter
    // leaves the least lag where it was, and a lag past a frame's slack shows as the game behind. After a change of its delay the member
    // gets there a frame at a time (LocalSchedule, on quiet frames: many seconds in a busy fight), and until then its lag by the new delay
    // reads off by the frames it has to go: higher after a rise, coming back down; lower after a drop, climbing back as it steps down.
    // So the history starts over (restart()), and the least lag of the kRecent before the change is the floor the slip is measured from
    // until the lag a kSpan before is back at it
    class Pace
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr std::chrono::milliseconds kSpan{3000}, kRecent{500};

        void add(Clock::time_point at, int lag)
        {
            lags_.push_back({at, lag});
            while (at - lags_.front().first > kSpan + kRecent)
                lags_.pop_front();
            if (floor_ != kNone && least(at, kSpan, kSpan + kRecent) != kNone && least(at, kSpan, kSpan + kRecent) >= floor_)
                floor_ = kNone;   // the lag a kSpan ago is back where it was before the change: the history alone measures the slip
        }

        // the member's delay changed (the server advised another)
        void restart(Clock::time_point now)
        {
            floor_ = least(now, std::chrono::milliseconds(0), kRecent);
            lags_.clear();
        }

        bool keeping(Clock::time_point now, uint32_t delay, uint32_t window) const
        {
            if (lags_.empty())
                return true;
            if (lags_.back().second > static_cast<int>(delay + window))
                return false;
            // a history younger than kSpan plus kRecent (the fight's first seconds, or since a change of delay) measures the slip from its
            // oldest kRecent, once it holds two
            const auto held = std::chrono::duration_cast<std::chrono::milliseconds>(now - lags_.front().first);
            const std::chrono::milliseconds span = std::min<std::chrono::milliseconds>(held, kSpan + kRecent);
            const int recent = least(now, std::chrono::milliseconds(0), kRecent),
                      before = span >= 2 * kRecent ? least(now, span - kRecent, span) : kNone;
            return recent == kNone || before == kNone || recent - (floor_ == kNone ? before : std::max(before, floor_)) < 1;
        }

    private:
        static constexpr int kNone = std::numeric_limits<int>::max();

        // the least lag added between `from` and `to` before `now` (kNone: none)
        int least(Clock::time_point now, std::chrono::milliseconds from, std::chrono::milliseconds to) const
        {
            int out = kNone;
            for (const auto &[at, lag] : lags_)
                if (now - at >= from && now - at <= to)
                    out = std::min(out, lag);
            return out;
        }

        std::deque<std::pair<Clock::time_point, int>> lags_;
        int floor_ = kNone;   // the least lag before the last change of delay, while the lag a kSpan ago is under it
    };

    // Whether a member's game cannot hold the clock's frame rate (#124: the match then drops to 30 Hz), from its clock lag (the frames its
    // game trails the sealed ones, as Pace gets it). The least lag of each kWindow is what the game keeps up with, a path's jitter left
    // out; a game too slow for the rate has it rising window after window: kRises rises in a row, kRise frames or more in all. A hitch
    // (a stage load, a page in the background) steps it up once and a stop adds nothing (no proposals); a game catching up has it falling.
    // A steep fall, kSteepRises rises in a row and kSteep frames or more in all (a game at 40 frames a second or fewer), is switched
    // sooner: it still runs the frames up to the switch at 60, and a game at 33 switched after kRises is too far behind by then to catch
    // up within the clock's allowance at 30
    class RateWatch
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr std::chrono::milliseconds kWindow{1000};
        static constexpr int kRises = 5, kRise = 15, kSteepRises = 3, kSteep = 60;

        void add(Clock::time_point at, int lag)
        {
            if (started_ && at - lastAt_ >= kWindow)   // a stop (nothing proposed for a window or more): the rises before it end
                restart();
            lastAt_ = at;
            if (!started_)
            {
                started_ = true, windowAt_ = at, windowLeast_ = lag;
                return;
            }
            if (at - windowAt_ < kWindow)
            {
                windowLeast_ = std::min(windowLeast_, lag);
                return;
            }
            close(windowLeast_);
            windowAt_ = at, windowLeast_ = lag;
        }

        // the member's delay changed: its lag reads off by the change, so the rises count again from the next window
        void restart() { started_ = false, rises_ = 0, runFrom_ = last_ = kNone; }

        bool fallingBehind() const
        {
            return (rises_ >= kRises && last_ - runFrom_ >= kRise) || (rises_ >= kSteepRises && last_ - runFrom_ >= kSteep);
        }

    private:
        static constexpr int kNone = std::numeric_limits<int>::max();

        void close(int least)
        {
            if (last_ != kNone && least > last_)
                ++rises_;
            else
                rises_ = 0, runFrom_ = least;
            last_ = least;
        }

        bool started_ = false;
        Clock::time_point windowAt_{}, lastAt_{};   // the window's start, and the newest lag added
        int windowLeast_ = 0, rises_ = 0;
        int runFrom_ = kNone, last_ = kNone;   // the least lag the rising run started from, and the last window's
    };

    // The delay (frames) to advise a member from its own figures only: its round trip (the level RttWindow gives) and its rollback window.
    // A member without rollback runs frame G once the sealed G came back and samples its input at G's end, a frame later, for G + delay:
    // that proposal reaches the server in time when the delay covers that frame and the round trip. A window of W lets it run W frames
    // past its newest sealed one, so it needs W frames less
    inline uint32_t adviseDelay(uint32_t rttMs, uint32_t window, double frameMs)
    {
        const double need = 1.0 + std::ceil((rttMs + kMarginMs) / frameMs - 1e-9) - static_cast<double>(window);
        return static_cast<uint32_t>(std::clamp(need, 1.0, static_cast<double>(kMaxDelayFrames)));
    }

    // The delay a member starts at with ServerConfig::clockOwnStart: its own (adviseDelay of its round trip, at least 2 as
    // proto::startDelay), or 0 for the fight's `fightDelay`: when its round trip is not measured yet (a browser's reads 0 until its first
    // pong), when a delay is forced (--forced-delay: every member plays at it), or when its own is no lower
    inline uint32_t ownStartDelay(bool rttKnown, uint32_t rttMs, uint32_t fightDelay, bool forced, double frameMs)
    {
        if (!rttKnown || forced)
            return 0;
        const uint32_t own = std::max<uint32_t>(2u, adviseDelay(rttMs, 0, frameMs));
        return own < fightDelay ? own : 0;
    }

    // A member's slack: how long before its frame's deadline each proposal arrived (negative: late), over the last kWindow. It corrects the
    // advised delay for what the round trip does not show (the member's own frame time, its send loop, jitter on its uplink): one frame
    // more once more than kLateShare of a window's frames came late (a late proposal costs that press a frame, a frame of delay costs
    // every press, so a few late ones are let be), and once the window's kFallShare percentile of proposals came with more than a frame
    // plus the margin to spare, as many frames less as it had to spare beyond the margin (a stall's frames come back in one step, and an
    // outlier or two, a phone's network hiccup, no longer hold them), with the window full: at least a quarter of its frames' proposals in
    // it, and the member still sending. A fall leaves fewer late than a rise needs, so proposals that come late now and then, about as
    // often as a rise needs, hold the delay instead of moving it up and down. After a change of the delay (restart()) it ignores the
    // proposals of the next kHold, which the member made before its delay moved (it moves a frame at a time, on a quiet frame:
    // LocalSchedule), then starts the window over. After a drop the slack made it lowers nothing more until the
    // member got there: a full second of its proposals (a quarter of its frames' at least) has a median slack within half a frame of
    // the window's before the drop less the frames dropped (a member in a busy fight may take many seconds, and until then its proposals
    // still carry the old slack), for kWindow plus kHold at most (a member whose slack rose meanwhile never shows the target; a lowering
    // made too soon is undone by the late share). A change the slack makes before then moves that target by as much; a change of the
    // path or the window does not (a shorter round trip, or a larger window to run ahead in, brings its proposals in sooner by as much)
    class Slack
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr std::chrono::milliseconds kWindow{8000}, kHold{2000}, kRecent{1000};
        static constexpr double kLateShare = 0.05, kFallShare = 0.01;

        void add(Clock::time_point at, double slackMs)
        {
            if (at < holdUntil_)
                return;
            samples_.push_back({at, slackMs});
            evict(at);
        }

        // the member's delay changed: what it sends next is not yet at the new delay. `dropMs`: the frames the slack took off it, in ms
        // (negative: added; 0: the change was its path's or its window's)
        void restart(Clock::time_point now, double dropMs = 0.0)
        {
            double least = 0, median = 0;
            if (reaching_)
                reachMs_ -= dropMs;
            else if (dropMs > 0.0 && summary(least, median))
                reaching_ = true, reachMs_ = median - dropMs, reachUntil_ = now + kWindow + kHold;
            samples_.clear();
            holdUntil_ = now + kHold;
        }

        // the slack of the proposals in the window now (ms): the least and the median; false with none
        bool summary(double &least, double &median) const
        {
            double low = 0, p1 = 0;
            int late = 0, n = 0;
            return summary(least, median, low, late, n, p1);
        }
        // the same, with the tenth percentile, how many came late, how many there are and the kFallShare (first) percentile: the shape
        // of the tail the delay is set by (its fall goes by the first: change)
        bool summary(double &least, double &median, double &low, int &late, int &n, double &p1) const
        {
            if (samples_.empty())
                return false;
            std::vector<double> v;
            for (const Sample &s : samples_)
                v.push_back(s.ms);
            std::sort(v.begin(), v.end());
            least = v.front(), median = v[v.size() / 2], low = v[v.size() / 10], p1 = v[static_cast<size_t>(v.size() * kFallShare)];
            late = static_cast<int>(std::count_if(v.begin(), v.end(), [](double ms) { return ms < 0.0; }));
            n = static_cast<int>(v.size());
            return true;
        }

        // +1, 0 or minus the frames to take off: the change to make to the member's delay now
        int change(Clock::time_point now, double frameMs)
        {
            evict(now);
            double least = 0, median = 0, low = 0, p1 = 0;
            int late = 0, n = 0;
            if (!summary(least, median, low, late, n, p1))
                return 0;
            if (late > std::lround(kLateShare * std::chrono::duration<double, std::milli>(kWindow).count() / frameMs))
                return 1;
            if (reaching_ && now >= reachUntil_)
                reaching_ = false;   // it never showed the target (its slack rose meanwhile): the window decides as usual
            if (reaching_)
            {
                if (now - samples_.front().at < kRecent)
                    return 0;
                std::vector<double> recent;
                for (const Sample &s : samples_)
                    if (now - s.at <= kRecent)
                        recent.push_back(s.ms);
                if (static_cast<double>(recent.size()) * frameMs * 4.0 < std::chrono::duration<double, std::milli>(kRecent).count())
                    return 0;
                std::sort(recent.begin(), recent.end());
                if (recent[recent.size() / 2] > reachMs_ + frameMs / 2.0)
                    return 0;
                reaching_ = false;   // it got there: the window starts with its last second
                while (now - samples_.front().at > kRecent)
                    samples_.pop_front();
                return 0;
            }
            const double spanMs = std::chrono::duration<double, std::milli>(now - samples_.front().at).count();
            const bool full = now - samples_.front().at >= kWindow - kRecent && now - samples_.back().at <= kRecent &&
                              static_cast<double>(samples_.size()) * frameMs * 4.0 >= spanMs;
            return full && p1 > frameMs + kMarginMs ? -static_cast<int>(std::floor((p1 - kMarginMs) / frameMs)) : 0;
        }

    private:
        void evict(Clock::time_point now)
        {
            while (!samples_.empty() && now - samples_.front().at > kWindow)
                samples_.pop_front();
        }
        struct Sample
        {
            Clock::time_point at;
            double ms;
        };
        std::deque<Sample> samples_;
        Clock::time_point holdUntil_{};
        bool reaching_ = false;   // a drop the member has not reached yet, by its proposals' slack
        double reachMs_ = 0.0;    // the median slack its proposals have once it got there
        Clock::time_point reachUntil_{};   // when the gate gives up waiting for that
    };

    // A member's delay on the clock: its own path (adviseDelay of the rise level of its round trip, up at once; of the fall level plus a
    // fifth of a frame, down only below that, so a round trip on a frame boundary does not move it back and forth) plus the slack's bias,
    // which is held so the sum stays between 1 and kMaxDelayFrames (a bias past a bound would wind up and keep the delay there long after
    // the path changed) and adds kMaxSlackFrames at most (lateness past that is a game behind the sealed frames, Pace, which no delay
    // helps). Lateness seen while the path rises is that rise, which the path's part already covers: it adds no bias
    class DelayAdvice
    {
    public:
        static constexpr double kFallMarginFrames = 0.2;

        uint32_t update(uint32_t riseRttMs, uint32_t fallRttMs, uint32_t window, double frameMs, int slackChange)
        {
            const uint32_t up = adviseDelay(riseRttMs, window, frameMs),
                           down = adviseDelay(static_cast<uint32_t>(fallRttMs + kFallMarginFrames * frameMs), window, frameMs);
            const uint32_t before = own_;
            own_ = up >= own_ ? up : std::min(own_, down);
            if (before != 0 && own_ > before && slackChange > 0)   // 0: its first figures, no path it had rose
                slackChange = 0;
            bias_ = std::clamp(bias_ + slackChange, 1 - static_cast<int>(own_),
                               std::min(static_cast<int>(kMaxSlackFrames), static_cast<int>(kMaxDelayFrames) - static_cast<int>(own_)));
            return static_cast<uint32_t>(static_cast<int>(own_) + bias_);
        }
        // with the slack's verdict now: the slack starts over when the delay moved (what the member sends next is not at the new delay
        // yet: it moves a frame at a time) or its verdict moved the bias (spent, even when the path moved the delay back)
        uint32_t update(uint32_t riseRttMs, uint32_t fallRttMs, uint32_t window, double frameMs, Slack &slack, Slack::Clock::time_point now)
        {
            const int bias = bias_;
            const uint32_t before = static_cast<uint32_t>(static_cast<int>(own_) + bias_);
            const uint32_t d = update(riseRttMs, fallRttMs, window, frameMs, slack.change(now, frameMs));
            // the bias's move is what the member's proposals' slack moves by once it got there (a move of the path or the window brings
            // them in sooner or later by as much)
            if (d != before || bias_ != bias)
                slack.restart(now, (bias - bias_) * frameMs);
            return d;
        }
        uint32_t own() const { return own_; }
        int bias() const { return bias_; }

    private:
        uint32_t own_ = 0;
        int bias_ = 0;
    };
}
