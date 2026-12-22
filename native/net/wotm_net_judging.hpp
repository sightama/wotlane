// ABOUTME: What the server's Holdback and pace watch judge each seat of a match by: how far its inputs trail the lead, less what its longer
// ABOUTME: path and shorter delay explain, and the match's first missing frame. Pure (Server::holdbackTick reads the seats); tested in wotm_net_test.
#pragma once

#include "wotm_net_holdback.hpp"
#include "wotm_net_pacewatch.hpp"
#include "wotm_net_proto.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace wotm_net
{
// One seat of a match as the server sees it
struct JudgedSeat
{
    bool gone = false;          // its player left
    bool connected = true;      // it has a connection (a peer)
    bool catchingUp = false;    // a joiner still catching up: its seat is the bot's until its takeover
    bool away = false;          // its game is in the background
    uint32_t reach = 0;         // the frame its inputs reach (Server::reach)
    uint32_t nextMissing = 0;   // its first input not in yet
    uint32_t rttHighMs = 0;     // its round trip, high side (Server::rttHighOf)
    uint32_t usualMs = 0;       // its usual round trip (RttWindow::baseMs; the high one before there is any)
    uint32_t path = 0;          // the delay its round trips call for (Slot::path)
    uint32_t spreadMs = 0;      // how far its worst recent round trips rise above its usual one (RttWindow::spreadMs)
};

struct SeatJudging
{
    uint32_t frame = 0xFFFFFFFFu;               // the match's first missing frame (none: no seat counts)
    std::vector<Holdback::Member> holdback;     // per seat, in order
    std::vector<PaceWatch::Member> pace;        // per seat, in order
};

// Only a member playing its seat counts: a gone seat holds nothing back, and a joiner still catching up plays no seat yet, so neither its
// reach (the lead), its missing input (the frame), its round trip nor its delay (the paths the members are measured against) is any
// member's. A seat with no connection still holds the frame and the lead, but is judged by neither
inline SeatJudging judgeSeats(const std::vector<JudgedSeat> &seats, double frameMs)
{
    SeatJudging j;
    uint32_t lead = 0;
    for (const JudgedSeat &s : seats)
        if (!s.gone && !s.catchingUp)
        {
            lead = std::max(lead, s.reach);
            j.frame = std::min(j.frame, s.nextMissing);
        }
    // each member's trail, less what its longer path to the server alone accounts for (the holdback: one way, at most 2 frames; the
    // note: its usual round trip, one way, and its shorter input delay)
    const size_t n = seats.size();
    std::vector<uint32_t> rtt(n, 0), usual(n, 0);
    uint32_t minRtt = 0xFFFFFFFFu, minUsual = 0xFFFFFFFFu, maxPath = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const JudgedSeat &s = seats[i];
        if (s.gone || !s.connected || s.catchingUp)
            continue;
        rtt[i] = s.rttHighMs;
        usual[i] = s.usualMs;
        minRtt = std::min(minRtt, rtt[i]);
        minUsual = std::min(minUsual, usual[i]);
        maxPath = std::max(maxPath, s.path);
    }
    for (size_t i = 0; i < n; ++i)
    {
        const JudgedSeat &s = seats[i];
        const bool active = !s.gone && s.connected && !s.catchingUp;
        uint32_t behind = 0, trail = 0;
        if (active)
        {
            behind = lead - s.reach;
            trail = PaceWatch::compensate(behind, usual[i], minUsual, s.path, maxPath, frameMs);
            const uint32_t path = Holdback::latencyFrames(rtt[i], minRtt, frameMs);
            behind = behind > path ? behind - path : 0u;
        }
        j.holdback.push_back({behind, s.away, active});
        j.pace.push_back({trail, s.away, active, active ? s.spreadMs : 0u, active && proto::overDelayCap(usual, i, frameMs)});
    }
    return j;
}
}   // namespace wotm_net
