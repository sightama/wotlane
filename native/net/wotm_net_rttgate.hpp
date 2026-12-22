// ABOUTME: Which round trips of a connection the server's delay advice takes after that connection carried a state transfer: a ping that
// ABOUTME: waited behind our own saved state reads as seconds (#590). Server only (Server::paceTick); tested in wotm_net_test.
#pragma once

#include <cstdint>

namespace wotm_net
{
// Fed every tick with whether the connection carries a state transfer now and its round-trip reading. None counts while it carries one,
// nor one from a ping sent before it ended, nor the first from a ping sent after (the end of our bytes may still be on the way); every
// one after does, however long, so a link that is truly slow still raises the delay. A new value is a new pong, whose ping went out its
// value before it was first seen. A reading that holds one value counts once the end is more than that value and two ping gaps behind:
// a ping sent after the end has come back with it. A connection that never carried a transfer counts every reading
class RttGate
{
public:
    static constexpr int64_t kPingGapsMs = 1000;   // two of the server's 500 ms WebSocket pings

    bool counts(bool carrying, uint32_t rttMs, int64_t nowMs)
    {
        const bool changed = !haveValue_ || rttMs != value_;
        if (changed)
            haveValue_ = true, value_ = rttMs, firstSeenMs_ = nowMs;
        if (carrying)
        {
            everCarried_ = carrying_ = true;
            fresh_ = 0;
            return false;
        }
        if (carrying_)
            carrying_ = false, endMs_ = nowMs;
        if (!everCarried_ || fresh_ >= 2)
            return true;
        if (changed && firstSeenMs_ - static_cast<int64_t>(value_) > endMs_)
            ++fresh_;
        else if (!changed && nowMs - endMs_ > static_cast<int64_t>(value_) + kPingGapsMs)
            fresh_ = 2;
        return fresh_ >= 2;
    }

private:
    bool haveValue_ = false, everCarried_ = false, carrying_ = false;
    uint32_t value_ = 0;
    int64_t firstSeenMs_ = 0, endMs_ = 0;
    int fresh_ = 0;   // readings from pings sent after the end (2: counting again)
};
}   // namespace wotm_net
