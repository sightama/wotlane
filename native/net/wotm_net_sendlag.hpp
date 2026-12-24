// ABOUTME: How late what the server sent on one ordered connection is: each ping that follows the data comes back only after the other
// ABOUTME: end read what went before it, so a ping still out past the link's base round trip says how long the data waits (WsLink).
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
        // a round trip on an empty line (a clean ping's) at least this often, or one within kConfirmUs of it: a link a little slower than
        // the stream never empties by itself, and with only queued round trips the base would follow the queue up
        static constexpr uint64_t kCleanEveryUs = 10'000'000;
        static constexpr uint64_t kConfirmUs = 5'000;

        // what a ping follows: nothing in particular (Plain), data whose reading it times (AfterData: a frame), or nothing of the
        // caller's at all (Clean: next() said PingFirst); a clean ping counts only on an empty line, with every ping after data back
        enum class Mark { Plain, AfterData, Clean };
        void pingSent(uint64_t sentUs, Mark mark = Mark::Plain)
        {
            if (mark == Mark::Clean && lineEmpty())
                cleanOut_ = sentUs;
            if (mark == Mark::AfterData)
                afterDataOut_ = sentUs;
            out_.push_back(sentUs);
            if (out_.size() > kMaxOut)   // the marks stay: a stalled line is not empty, a later pong clears them
                out_.pop_front();
        }

        // the pong of the ping sent at `sentUs`, back at `nowUs` (one of a ping this side did not send is ignored)
        void pongBack(uint64_t sentUs, uint64_t nowUs)
        {
            const auto it = std::find(out_.begin(), out_.end(), sentUs);
            if (it == out_.end() || nowUs < sentUs)
                return;
            out_.erase(out_.begin(), it + 1);   // in order: the ones before it are answered too
            if (afterDataOut_ != 0 && afterDataOut_ <= sentUs)
                afterDataOut_ = 0;
            const uint64_t rtt = nowUs - sentUs;
            if (cleanOut_ != 0 && cleanOut_ == sentUs)
                cleanRttUs_ = rtt, lastCleanUs_ = nowUs, cleanOut_ = 0;
            else if (cleanOut_ != 0 && cleanOut_ < sentUs)   // its own pong skipped: a later one is longer by what followed it
                cleanOut_ = 0;
            if (cleanRttUs_ != 0 && rtt <= cleanRttUs_ + kConfirmUs)   // the empty line seen again
                cleanRttUs_ = std::min(cleanRttUs_, rtt), lastCleanUs_ = nowUs;
            while (!rtts_.empty() && rtts_.back().second >= rtt)   // the fastest of the window, kept as a falling run
                rtts_.pop_back();
            rtts_.push_back({nowUs, rtt});
            while (rtts_.front().first + kBaseWindowUs < nowUs)
                rtts_.pop_front();
        }

        // the window's fastest round trip, or the clean one when faster (it stays until the next replaces it)
        uint64_t baseUs() const
        {
            const uint64_t window = rtts_.empty() ? 0 : rtts_.front().second;
            return cleanRttUs_ != 0 && (window == 0 || cleanRttUs_ < window) ? cleanRttUs_ : window;
        }

        // how long past the base the oldest ping still out has been on its way (0 when none is out)
        uint64_t lateUs(uint64_t nowUs) const
        {
            if (out_.empty() || nowUs < out_.front())
                return 0;
            const uint64_t age = nowUs - out_.front();
            return age > baseUs() ? age - baseUs() : 0;
        }

        // whether a new frame may go now: while what is on the way is not late by more than `lateBudgetUs`; but once no round trip on an
        // empty line came back (nor confirmed) for kCleanEveryUs, only once the line is empty, and with a clean ping before it (PingFirst)
        enum class Next { Hold, Send, PingFirst };
        Next next(uint64_t nowUs, uint64_t lateBudgetUs) const
        {
            if (cleanOut_ == 0 && nowUs >= lastCleanUs_ + kCleanEveryUs)
                return lineEmpty() ? Next::PingFirst : Next::Hold;
            return lateUs(nowUs) <= lateBudgetUs ? Next::Send : Next::Hold;
        }

        // nothing the caller marked is still on the way: the ping after its last data is back
        bool lineEmpty() const { return afterDataOut_ == 0; }
        size_t outstanding() const { return out_.size(); }
        uint64_t lastSentUs() const { return out_.empty() ? 0 : out_.back(); }

    private:
        std::deque<uint64_t> out_;                           // the send times of the pings not answered yet, oldest first
        std::deque<std::pair<uint64_t, uint64_t>> rtts_;     // (when it came back, round trip): rising, the front the window's fastest
        uint64_t cleanOut_ = 0;                              // the send time of the clean ping still out (0: none)
        uint64_t lastCleanUs_ = 0;                           // when the last clean ping's pong came back, or one confirmed its round trip
        uint64_t cleanRttUs_ = 0;                            // the clean round trip (0: none yet), part of the base
        uint64_t afterDataOut_ = 0;                          // the send time of the last ping after data, while it is out (0: none)
    };
}   // namespace wotm_net
