// ABOUTME: How late a connection's pings come back over its base round trip: the queue our own sends built in front of the player (#590).
// ABOUTME: Server only, no network code (the caller feeds pings sent and pongs seen); tested in wotm_net_test.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <utility>

namespace wotm_net
{
    // The server pings a connection (a WebSocket ping, each with a rising id) and sees pongs come back in order on that one stream. The
    // base is the fastest round trip of the last kBaseMs: the path with no queue on it. How late the connection runs now is the newest
    // answer's round trip over the base, or, while a ping waits, its age so far over the base, whichever is more (a queue that grows
    // shows before its pong comes back). A pong answers its own ping and every one sent before it (a WebSocket may answer only the
    // newest of the pings that reached it together)
    class PingLateness
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr std::chrono::milliseconds kBaseMs{30000};

        // a ping went out; ids rise
        void sent(uint64_t id, Clock::time_point at) { pending_.emplace_back(id, at); }

        // the pong of ping `id` was seen
        void answered(uint64_t id, Clock::time_point at)
        {
            bool found = false;
            Clock::time_point sentAt{};
            while (!pending_.empty() && pending_.front().first <= id)
            {
                if (pending_.front().first == id)
                    found = true, sentAt = pending_.front().second;
                pending_.pop_front();
            }
            if (!found)   // an old pong again, or one for no ping of ours
                return;
            newestMs_ = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(at - sentAt).count());
            answers_.emplace_back(at, newestMs_);
            while (answers_.size() > 1 && at - answers_.front().first > kBaseMs)
                answers_.pop_front();
        }

        // the fastest round trip of the last kBaseMs, 0 before the first answer
        uint32_t baseMs() const
        {
            uint32_t base = 0;
            for (const auto &a : answers_)
                base = base == 0 ? a.second : std::min(base, a.second);
            return base;
        }

        // how late the connection runs at `now`, 0 before the first answer
        uint32_t lateMs(Clock::time_point now) const
        {
            if (answers_.empty())
                return 0;
            const uint32_t base = baseMs();
            uint32_t late = newestMs_ > base ? newestMs_ - base : 0u;
            if (!pending_.empty())
            {
                const auto waited = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - pending_.front().second).count());
                late = std::max(late, waited > base ? waited - base : 0u);
            }
            return late;
        }

    private:
        std::deque<std::pair<uint64_t, Clock::time_point>> pending_;   // pings not answered yet, oldest first
        std::deque<std::pair<Clock::time_point, uint32_t>> answers_;   // when each answer of the last kBaseMs came, and its round trip
        uint32_t newestMs_ = 0;
    };
}
