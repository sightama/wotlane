// ABOUTME: Per-monster bookkeeping of one fight: respawns left, kills and deaths of each monster slot (players first, then the AIs).
// ABOUTME: Pure data, apart from guest RAM so native/tests can drive it; Last Monster Standing fills it and other modes can read and fill it.
#pragma once

#include <type_traits>

namespace wotm::fightbook
{
inline constexpr int kMaxSlots = 24;

class Book
{
public:
    // A new fight: `slots` monsters (clamped to kMaxSlots), each with `respawns` respawns and no kills or deaths
    void reset(int respawns, int slots)
    {
        n_ = slots < 0 ? 0 : slots > kMaxSlots ? kMaxSlots : slots;
        for (int s = 0; s < kMaxSlots; ++s)
            e_[s] = Entry{s < n_ ? respawns : 0, 0, 0};
    }
    int slots() const { return n_; }
    int respawnsLeft(int s) const { return valid(s) ? e_[s].respawns : 0; }
    int kills(int s) const { return valid(s) ? e_[s].kills : 0; }
    int deaths(int s) const { return valid(s) ? e_[s].deaths : 0; }

    // Uses one respawn of slot `s`; false (and nothing changes) when it has none left
    bool spendRespawn(int s)
    {
        if (!valid(s) || e_[s].respawns <= 0)
            return false;
        --e_[s].respawns;
        return true;
    }

    // Slot `s` loses the respawns it had left (the debug "win the fight" brings the CPUs down for good)
    void clearRespawns(int s)
    {
        if (valid(s))
            e_[s].respawns = 0;
    }

    // Slot `victim` went down; `killer` is the slot that did it, -1 for none (the army, a fall). A monster that takes itself out
    // gets a death and no kill. Slots out of range are ignored.
    void recordDeath(int victim, int killer)
    {
        if (!valid(victim))
            return;
        ++e_[victim].deaths;
        if (valid(killer) && killer != victim)
            ++e_[killer].kills;
    }

private:
    struct Entry
    {
        int respawns = 0, kills = 0, deaths = 0;
    };
    bool valid(int s) const { return s >= 0 && s < n_; }
    Entry e_[kMaxSlots];
    int n_ = 0;
};
static_assert(std::is_trivially_copyable_v<Book>, "the rollback snapshot copies a Book as plain bytes");
}
