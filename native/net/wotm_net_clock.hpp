// ABOUTME: The server clock (docs/investigacoes/2026-12-06/server-clock): a seat's proposed inputs and the rule a frame is sealed by
// ABOUTME: (on time, late and merged, missing and repeated), the delay a member is advised from its own path, and its measured slack.
#pragma once

#include "wotm_lockstep.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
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

    // The delay (frames) to advise a member from its own figures only: its round trip (the level RttWindow gives) and its rollback window.
    // A member without rollback runs frame G once the sealed G came back, so its proposal for G + delay reaches the server in time when
    // the delay covers the round trip; a window of W lets it run W frames past its newest sealed one, so it needs W frames less
    inline uint32_t adviseDelay(uint32_t rttMs, uint32_t window, double frameMs)
    {
        const double need = std::ceil((rttMs + kMarginMs) / frameMs - 1e-9) - static_cast<double>(window);
        return static_cast<uint32_t>(std::clamp(need, 1.0, static_cast<double>(kMaxDelayFrames)));
    }

    // A member's slack: how long before its frame's deadline each proposal arrived (negative: late), over the last kWindow. It corrects the
    // advised delay for what the round trip does not show (the member's own frame time, its send loop, jitter on its uplink): one frame
    // more as soon as two proposals came late, one less once every proposal of a full window came with more than a frame plus the
    // margin to spare. After a change the window starts over, so the next one sees the new delay
    class Slack
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr std::chrono::milliseconds kWindow{8000};
        static constexpr int kLateToRise = 2;

        void add(Clock::time_point at, double slackMs)
        {
            samples_.push_back({at, slackMs});
            while (!samples_.empty() && at - samples_.front().at > kWindow)
                samples_.pop_front(), full_ = true;
        }

        // +1, -1 or 0: the change to make to the member's delay now
        int change(Clock::time_point now, double frameMs)
        {
            int late = 0;
            double least = 1e9;
            for (const Sample &s : samples_)
            {
                late += s.ms < 0.0 ? 1 : 0;
                least = std::min(least, s.ms);
            }
            int out = 0;
            if (late >= kLateToRise)
                out = 1;
            else if (!samples_.empty() && (full_ || now - samples_.front().at >= kWindow) && least > frameMs + kMarginMs)
                out = -1;
            if (out != 0)
                samples_.clear(), full_ = false;
            return out;
        }

    private:
        struct Sample
        {
            Clock::time_point at;
            double ms;
        };
        std::deque<Sample> samples_;
        bool full_ = false;   // samples older than the window were dropped: the window has been covered
    };
}
