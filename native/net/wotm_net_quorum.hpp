// ABOUTME: Decides what a state hash mismatch does to a lockstep match: the members whose state differs from a strict majority's are
// ABOUTME: taken out and the others play on; a tie ends the match for everyone. No network or game code; used by the server.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace wotm_net::quorum
{
    // one member's state hash for a frame (members already out of the match are left out by the caller)
    struct Vote
    {
        int slot = -1;
        uint64_t hash = 0;
    };

    struct Verdict
    {
        bool endAll = false;     // no hash is held by more than half of the members: nothing says who is right
        std::vector<int> out;    // the members whose state differs from the majority's, in slot order
        int reference = -1;      // a member of the majority (the out members' differing blocks are named against it)
        bool hasMajority = false; // a hash is held by more than half of the members (all of them when they agree), or the referee's
        uint64_t majority = 0;    // that hash: the state drop-in compares a joiner's with
        bool refereeOut = false;  // the referee's hash is no member's: the referee is the one out, and the rest is the members' quorum
    };

    // With three or more members, one bad or hostile PC no longer ends the match for everyone: the members outside the strict majority
    // are taken out (as when they leave; drop-in can bring them back). Two players who disagree, two against two, or a spread with no
    // hash held by more than half of the members end the match for everyone, as before.
    // With a referee (the server's own copy of the fight, docs/investigacoes/2026-12-05/server-sim): when a member holds its hash, that
    // hash is the truth and every member that differs is out, whatever the count. When no member holds it, the referee is the one out
    // and the members' quorum above decides.
    inline Verdict judge(const std::vector<Vote> &votes, std::optional<uint64_t> referee = std::nullopt)
    {
        Verdict v;
        if (votes.empty())
            return v;
        if (referee)
        {
            const auto agrees = std::find_if(votes.begin(), votes.end(), [&](const Vote &a) { return a.hash == *referee; });
            if (agrees == votes.end())
            {
                v = judge(votes);
                v.refereeOut = true;
                return v;
            }
            v.hasMajority = true;
            v.majority = *referee;
            v.reference = agrees->slot;
            for (const Vote &a : votes)
                if (a.hash != *referee)
                    v.out.push_back(a.slot);
            std::sort(v.out.begin(), v.out.end());
            if (v.out.empty())
                v.reference = -1;
            return v;
        }
        const Vote *best = nullptr;
        size_t bestCount = 0;
        for (const Vote &a : votes)
        {
            const size_t n = static_cast<size_t>(std::count_if(votes.begin(), votes.end(), [&](const Vote &b) { return b.hash == a.hash; }));
            if (n > bestCount)
                best = &a, bestCount = n;
        }
        if (bestCount * 2 <= votes.size())
        {
            v.endAll = true;
            return v;
        }
        v.hasMajority = true;
        v.majority = best->hash;
        if (bestCount == votes.size())
            return v;
        v.reference = best->slot;
        for (const Vote &a : votes)
            if (a.hash != best->hash)
                v.out.push_back(a.slot);
        std::sort(v.out.begin(), v.out.end());
        return v;
    }
}
