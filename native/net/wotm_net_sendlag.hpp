// ABOUTME: How late what the server sent on one ordered connection is: each ping that follows the data comes back only after the other
// ABOUTME: end read what went before it, so a ping still out past the link's base round trip says how long the data waits. Server only.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace wotm_net
{
    // Told of each ping sent (by its send time, which its pong carries back) and each pong. The base is the fastest round trip of the
    // last kBaseWindowUs: the link with no queue. lateUs is how far past that base the oldest ping still out has gone: how long what was
    // sent before it waits on the way (in the server's socket, a proxy, the slow link). The marks need not be pings: anything the other
    // end answers in order after reading what went before it (a client's acknowledgement) is told the same way
    class SendLag
    {
    public:
        static constexpr uint64_t kBaseWindowUs = 10'000'000;   // round trips this recent make the base (a path that got slower counts)
        static constexpr size_t kMaxOut = 64;                  // pings kept unanswered at most (a peer that never answers: the newest)

        void pingSent(uint64_t sentUs)
        {
            out_.push_back(sentUs);
            if (out_.size() > kMaxOut)
                out_.pop_front();
        }

        // the pong of the ping sent at `sentUs`, back at `nowUs` (one of a ping this side did not send is ignored)
        void pongBack(uint64_t sentUs, uint64_t nowUs)
        {
            const auto it = std::find(out_.begin(), out_.end(), sentUs);
            if (it == out_.end() || nowUs < sentUs)
                return;
            out_.erase(out_.begin(), it + 1);   // in order: the ones before it are answered too
            const uint64_t rtt = nowUs - sentUs;
            while (!rtts_.empty() && rtts_.back().second >= rtt)   // the fastest of the window, kept as a falling run
                rtts_.pop_back();
            rtts_.push_back({nowUs, rtt});
            while (rtts_.front().first + kBaseWindowUs < nowUs)
                rtts_.pop_front();
        }

        uint64_t baseUs() const { return rtts_.empty() ? 0 : rtts_.front().second; }

        // how long past the base the oldest ping still out has been on its way (0 when none is out)
        uint64_t lateUs(uint64_t nowUs) const
        {
            if (out_.empty() || nowUs < out_.front())
                return 0;
            const uint64_t age = nowUs - out_.front();
            return age > baseUs() ? age - baseUs() : 0;
        }

        size_t outstanding() const { return out_.size(); }
        uint64_t lastSentUs() const { return out_.empty() ? 0 : out_.back(); }

    private:
        std::deque<uint64_t> out_;                           // the send times of the pings not answered yet, oldest first
        std::deque<std::pair<uint64_t, uint64_t>> rtts_;     // (when it came back, round trip): rising, the front the window's fastest
    };
}   // namespace wotm_net
