// ABOUTME: Decides which member of a running lockstep match holds it back right now and whether its connection or its device looks to
// ABOUTME: blame, for a note on every page. No network or game code and nothing is dropped or changed by it; used by the server.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <vector>

namespace wotm_net
{
    // In lockstep the match runs at the pace of its slowest member. The server feeds this every ~100 ms; it names the member the others
    // keep waiting on once the match has really run under its rate for a few seconds, and says whether that member's round trips spread
    // widely or sit past what the input delay can cover (connection) or look steady (its device is behind). The note goes again a couple
    // of seconds after the pace is back. Unlike Holdback it never drops anyone, so it also speaks in a 2-player match and names members
    // sooner and on a smaller loss of pace.
    class PaceWatch
    {
    public:
        static constexpr double kGraceSec = 10.0;      // nobody in the first seconds of play (a page still loading holds every frame back)
        static constexpr double kLoadMaxSec = 60.0;    // a match that never moves is judged anyway
        static constexpr double kWindowSec = 5.0;      // the pace measured over this long...
        static constexpr double kShowShare = 0.75;     // ...under this share of the match's rate is a slowdown
        static constexpr double kRecentSec = 2.0;      // the latest stretch that must be slow too to show, and fast again to clear
        static constexpr double kRecoverShare = 0.92;
        static constexpr double kBlameSec = 0.5;       // a sample counts towards who is at the back only while the last half second ran slow
        static constexpr size_t kMinSamples = 20;      // a verdict needs this many samples in the window (a stalled server has fewer)
        static constexpr double kLastShare = 0.6;      // alone at the back in at least this share of the window's samples to be named
        static constexpr double kKeepShare = 0.3;      // ...and at least this much to stay named once shown
        static constexpr double kSwitchShare = 0.8;    // a shown cause changes when the window leans this far to the other one
        static constexpr uint32_t kConnectionMs = 40;  // round trips spread this much above their usual level are the connection

        enum class Cause { None, Connection, Device };
        struct Member
        {
            uint32_t behind = 0;        // frames this member's inputs trail the member furthest ahead, less what its path and delay explain
            bool away = false;          // its game is in the background (the holdback's business, never named here)
            bool active = true;         // still in the match
            uint32_t spreadMs = 0;      // how far its worst recent round trips rise above its usual one (RttWindow::spreadMs)
            bool rttOverCap = false;    // its usual round trip is longer than the input delay can cover
        };
        struct Note
        {
            int slot = -1;
            Cause cause = Cause::None;
        };

        // The trail that counts for a member: what its inputs trail by, less the frames its longer steady path (its usual round trip against
        // the shortest one, one way) and its shorter input delay (against the longest) account for. A healthy device on a far connection
        // trails that much and is not at the back. Not capped, since the note decides nothing and so gains nothing from a made-up round trip
        static uint32_t compensate(uint32_t trail, uint32_t rttMs, uint32_t minRttMs, uint32_t delay, uint32_t maxDelay, double frameMs)
        {
            const uint32_t path = rttMs > minRttMs && frameMs > 0 ? static_cast<uint32_t>((rttMs - minRttMs) / 2.0 / frameMs + 1e-6) : 0u;
            const uint32_t shorter = maxDelay > delay ? maxDelay - delay : 0u;
            return trail > path + shorter ? trail - path - shorter : 0u;
        }

        // t: seconds (any origin); frame: the match's frame (the first one some member's input is missing for); hz: the match's rate
        Note update(double t, uint32_t frame, int hz, const std::vector<Member> &members)
        {
            if (!seen_)
                seen_ = true, firstFrame_ = frame, firstSeen_ = t;
            if (!started_)
            {
                if (frame <= firstFrame_ && t - firstSeen_ < kLoadMaxSec)
                    return {};
                started_ = true, start_ = t;
            }
            if (t - start_ < kGraceSec || hz <= 0)
                return {};
            // the members' trail only says who is at the back while the match runs slow: in healthy play someone trails a frame or so
            const bool slowNow = paceSince(t, frame, kBlameSec) < kRecoverShare * hz;
            const int at = slowNow ? aloneAtBack(members) : -1;
            samples_.push_back({t, frame, at, at >= 0 && connectionLike(members[static_cast<size_t>(at)])});
            while (samples_.size() > 1 && samples_[1].t <= t - kWindowSec + 1e-6)
                samples_.pop_front();
            const Sample &first = samples_.front();
            const double span = t - first.t;
            if (span < kWindowSec - 1e-6 || samples_.size() < kMinSamples)
                return shown_ = {};
            const double pace = (frame >= first.frame ? frame - first.frame : 0u) / span;
            const double recent = paceSince(t, frame, kRecentSec);
            const bool slow = pace < kShowShare * hz && recent < kRecoverShare * hz;
            std::vector<int> last(members.size(), 0);
            for (const Sample &s : samples_)
                if (s.at >= 0 && static_cast<size_t>(s.at) < last.size())
                    ++last[static_cast<size_t>(s.at)];
            const double count = static_cast<double>(samples_.size());
            const auto named = [&](size_t i) { return members[i].active && !members[i].away; };
            const auto worst = std::max_element(last.begin(), last.end());
            if (worst != last.end() && slow && *worst >= kLastShare * count && named(static_cast<size_t>(worst - last.begin())))
                return shown_ = describe(static_cast<int>(worst - last.begin()));
            // already shown: it stays until the match is back at its rate, or it is no longer the one at the back, or it left
            if (shown_.slot >= 0 && static_cast<size_t>(shown_.slot) < last.size() && named(static_cast<size_t>(shown_.slot)) &&
                recent < kRecoverShare * hz && last[static_cast<size_t>(shown_.slot)] >= kKeepShare * count)
                return shown_ = describe(shown_.slot);
            return shown_ = {};
        }

    private:
        struct Sample
        {
            double t;
            uint32_t frame;
            int at;            // the member alone at the back, -1: none
            bool connection;   // its round trips spread widely or are over what the delay covers
        };

        // The member alone at the back (the only one with the largest trail, above 0) among those still in the match; -1: none, or the
        // member at the back is in the background, whose trail still hides everyone else's (it is the holdback's, not the next member's)
        static int aloneAtBack(const std::vector<Member> &members)
        {
            int at = -1;
            uint32_t most = 0;
            bool alone = false;
            for (size_t i = 0; i < members.size(); ++i)
            {
                if (!members[i].active)
                    continue;
                if (members[i].behind > most)
                    most = members[i].behind, at = members[i].away ? -1 : static_cast<int>(i), alone = !members[i].away;
                else if (members[i].behind == most)
                    alone = false;
            }
            return alone ? at : -1;
        }

        // frames a second over the last `sec` seconds up to this sample; effectively unlimited while there is not that much history
        double paceSince(double t, uint32_t frame, double sec) const
        {
            for (auto it = samples_.rbegin(); it != samples_.rend(); ++it)
                if (it->t <= t - sec + 1e-6)
                    return (frame >= it->frame ? frame - it->frame : 0u) / (t - it->t);
            return 1e9;
        }

        static bool connectionLike(const Member &m) { return m.spreadMs >= kConnectionMs || m.rttOverCap; }

        // The cause from the share of the window's samples (those where `slot` was at the back) that look like the connection. A first
        // verdict goes with the larger half; one already shown changes only when the window leans clearly the other way, so a device
        // whose round trips wobble for a moment does not flip the note
        Note describe(int slot) const
        {
            int total = 0, bad = 0;
            for (const Sample &s : samples_)
                if (s.at == slot)
                    ++total, bad += s.connection;
            const bool same = shown_.slot == slot;
            bool connection = bad >= 0.5 * total;
            if (same && shown_.cause == Cause::Device)
                connection = bad >= kSwitchShare * total;
            else if (same && shown_.cause == Cause::Connection)
                connection = bad > (1.0 - kSwitchShare) * total;
            return {slot, connection ? Cause::Connection : Cause::Device};
        }

        bool seen_ = false, started_ = false;
        uint32_t firstFrame_ = 0;
        double firstSeen_ = 0, start_ = 0;
        std::deque<Sample> samples_;
        Note shown_;
    };
}
