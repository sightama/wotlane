// ABOUTME: Which round trips of a connection the server's delay advice takes after that connection carried a state transfer: a ping that
// ABOUTME: waited behind our own saved state reads as seconds (#590). Server only (Server::pace, from WsLink's pongs); tested in wotm_net_test.
#pragma once

#include <algorithm>
#include <cstdint>

namespace wotm_net
{
// Told when the connection carries part of a state transfer (each part queued for it or received from it, and every pace tick while
// one is on its way) and of each pong that comes back with its ping's send time. After a transfer no round trip counts until two pongs
// have come back whose pings went out after the last moment the connection carried part of it (the end of our bytes may still be on the
// way, and a ping that waited behind them is our own transfer's, however long it takes to come back); from then on every one does,
// however long, so a link that is truly slow still raises the delay. A connection that never carried a transfer counts every one
class RttGate
{
public:
    void carried(int64_t nowMs)
    {
        everCarried_ = true;
        endMs_ = std::max(endMs_, nowMs);
        fresh_ = 0;
    }
    void pong(int64_t sentMs)
    {
        if (everCarried_ && sentMs > endMs_ && fresh_ < 2)
            ++fresh_;
    }
    bool counts() const { return !everCarried_ || fresh_ >= 2; }

private:
    bool everCarried_ = false;
    int64_t endMs_ = 0;
    int fresh_ = 0;   // pongs of pings sent after the end (2: counting again)
};
}   // namespace wotm_net
