// ABOUTME: Which round trips of a connection the server's delay advice takes after that connection carried a state transfer: a ping that
// ABOUTME: waited behind our own saved state reads as seconds (#590). Server only (Server::pace, from WsLink's pongs); tested in wotm_net_test.
#pragma once

#include <algorithm>
#include <cstdint>

namespace wotm_net
{
// Told when the connection carries part of a state transfer (each part queued for it or received from it, and every pace tick while
// one is on its way) and of each pong, with its ping's send time and when the pong was seen. After a transfer no round trip counts
// until the end of our bytes has drained: the first pong of a ping sent after the last part moves the end to when it was seen (the
// server pings every 100 ms, so several pings may have waited behind that tail), and the gate opens on the next pong whose ping left
// after that. From then on every round trip counts, however long, so a link that is truly slow still raises the delay. A connection
// that never carried a transfer counts every one
class RttGate
{
public:
    void carried(int64_t nowMs)
    {
        everCarried_ = true;
        endMs_ = std::max(endMs_, nowMs);
        fresh_ = 0;
    }
    void pong(int64_t sentMs, int64_t seenMs)
    {
        if (!everCarried_ || fresh_ >= 2 || sentMs <= endMs_)
            return;
        if (++fresh_ == 1)
            endMs_ = std::max(endMs_, seenMs);
    }
    bool counts() const { return !everCarried_ || fresh_ >= 2; }

private:
    bool everCarried_ = false;
    int64_t endMs_ = 0;
    int fresh_ = 0;   // pongs of pings sent after the end (1: the end moved to when that one came back; 2: counting again)
};
}   // namespace wotm_net
