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
    // keep waiting on once the match has really run under its rate for a few seconds, and says whether that member's round trip is long
    // or unsteady (connection) or looks like its device is behind (its path is as good as the best one's). The note goes again a couple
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
        static constexpr double kLastShare = 0.6;      // alone at the back in at least this share of the window's samples to be named
        static constexpr double kKeepShare = 0.3;      // ...and at least this much to stay named once shown
        static constexpr double kSwitchShare = 0.8;    // a shown cause changes when the window leans this far to the other one
        static constexpr uint32_t kConnectionMs = 40;  // a round trip this far above the best one's, or this unsteady, is the connection

        enum class Cause { None, Connection, Device };
        struct Member
        {
            uint32_t behind = 0;        // frames this member's inputs trail the member furthest ahead
            bool away = false;          // its game is in the background (the holdback's business, never named here)
            bool active = true;         // still in the match
            uint32_t pathExcessMs = 0;  // its round trip above the best member's
            uint32_t jitterMs = 0;      // how far its recent round trips spread
        };
        struct Note
        {
            int slot = -1;
            Cause cause = Cause::None;
        };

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
            if (t - start_ < kGraceSec)
                return {};
            const int at = aloneAtBack(members);
            samples_.push_back({t, frame, at, at >= 0 && connectionLike(members[static_cast<size_t>(at)])});
            while (samples_.size() > 1 && samples_[1].t <= t - kWindowSec + 1e-6)
                samples_.pop_front();
            const Sample &first = samples_.front();
            const double span = t - first.t;
            if (span < kWindowSec - 1e-6 || hz <= 0)
                return shown_ = {};
            const double pace = (frame - first.frame) / span;
            const double recent = recentPace(t, frame);
            const bool slow = pace < kShowShare * hz && recent < kRecoverShare * hz;
            std::vector<int> last(members.size(), 0);
            for (const Sample &s : samples_)
                if (s.at >= 0 && static_cast<size_t>(s.at) < last.size())
                    ++last[static_cast<size_t>(s.at)];
            const auto worst = std::max_element(last.begin(), last.end());
            const double count = static_cast<double>(samples_.size());
            if (worst != last.end() && slow && *worst >= kLastShare * count)
                return shown_ = describe(static_cast<int>(worst - last.begin()));
            // already shown: it stays until the match is back at its rate, or it is no longer the one at the back
            if (shown_.slot >= 0 && static_cast<size_t>(shown_.slot) < last.size() && recent < kRecoverShare * hz &&
                last[static_cast<size_t>(shown_.slot)] >= kKeepShare * count)
                return shown_ = describe(shown_.slot);
            return shown_ = {};
        }

    private:
        struct Sample
        {
            double t;
            uint32_t frame;
            int at;   // the member alone at the back, -1: none
            bool connection;   // its round trip was long or unsteady
        };

        // the member alone at the back (the only one with the largest trail, above 0) among those active and not away; -1: none
        static int aloneAtBack(const std::vector<Member> &members)
        {
            int at = -1;
            uint32_t most = 0;
            bool alone = false;
            for (size_t i = 0; i < members.size(); ++i)
            {
                if (!members[i].active || members[i].away)
                    continue;
                if (members[i].behind > most)
                    most = members[i].behind, at = static_cast<int>(i), alone = true;
                else if (members[i].behind == most)
                    alone = false;
            }
            return alone ? at : -1;
        }

        // frames a second over the last kRecentSec; effectively unlimited while the window holds less than that
        double recentPace(double t, uint32_t frame) const
        {
            for (auto it = samples_.rbegin(); it != samples_.rend(); ++it)
                if (it->t <= t - kRecentSec + 1e-6)
                    return (frame - it->frame) / (t - it->t);
            return 1e9;
        }

        static bool connectionLike(const Member &m) { return m.pathExcessMs >= kConnectionMs || m.jitterMs >= kConnectionMs; }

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
