// ABOUTME: Network match state shared between the game thread (wotm_sync.inc writes) and the window thread (wotm_present.inc shows the
// ABOUTME: message; online, the debug keys that affect the game are off: F1 cheats, F5 free camera, F6/F7/F8 pause and snapshots).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "wotm_seats.hpp"

namespace wotm_netstatus
{
    inline std::atomic<bool> g_active{false};    // network match (WOTM_NET)
    inline std::atomic<bool> g_waiting{false};   // the game thread is stopped waiting on the network (the watchdog doesn't count it as a hang)
    inline std::atomic<uint32_t> g_pingMs{0};     // round trip to the server
    inline std::atomic<uint32_t> g_delay{0};      // the match's input delay, in frames
    // a spectator (WOTM_NETWATCH): the corner shows who it follows and how far behind the newest input it runs, in frames
    inline std::atomic<bool> g_watching{false};
    inline std::atomic<uint32_t> g_lag{0};
    // the seats parked now (bit n: seat n; wotm_world.inc parkSeats), which a spectator does not follow (wotm_live.inc watchKeys)
    inline std::atomic<uint32_t> g_parkedSeats{0};
    // the view this PC shows: WOTM_LOCALPLAYER=<n> (1..30) as seat n - 1 (4..29: players 5..30, the native chase camera), -1 for every
    // view as the game composes them; a spectator switches it with the keys (wotm_live.inc watchKeys). Drawing only: no game code reads
    // it, and its one reader in the hooks, the chase view's HUD (wotm_overrides.cpp emitChaseHud), reads guest RAM and emits native
    // rectangles. What the game does see is whether WOTM_LOCALPLAYER is set at all (wotm_multi::perPlayerViews: per-player views in a
    // 2-player fight, and the health icon's x on view 1), which every online client and the server's copy set
    inline int localViewOf(const char *e)
    {
        const int n = e ? std::atoi(e) : 0;
        return n >= 1 && n <= wotm::seats::maxSeats(true) ? n - 1 : -1;   // past 16: a big-map world's seats (the past-16 tables)
    }
    inline std::atomic<int> g_localView{localViewOf(std::getenv("WOTM_LOCALPLAYER"))};
    // the game slot of that seat (wotm::seats::slotOfSeat: 0 to 3 a game player's view, 4 + k pad AI k's chase camera), -1 for every view
    inline int localSlot() { return wotm::seats::slotOfSeat(g_localView.load(std::memory_order_relaxed), wotm::seats::envGamePlayers()); }
    inline std::mutex g_mx;
    inline std::string g_message;                // line in the center of the screen; empty means nothing
    inline std::vector<std::string> g_names;     // the seats' names (Start), for the spectator's line

    inline void setMessage(const std::string &m)
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_message = m;
    }
    inline std::string message()
    {
        std::lock_guard<std::mutex> lk(g_mx);
        return g_message;
    }
    // clears the line only while it is still `m` (another's line, set since, stays)
    inline void clearMessage(const std::string &m)
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_message == m)
            g_message.clear();
    }
    inline void setNames(const std::vector<std::string> &names)
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_names = names;
    }
    inline std::string nameOf(int seat)
    {
        std::lock_guard<std::mutex> lk(g_mx);
        return seat >= 0 && static_cast<size_t>(seat) < g_names.size() ? g_names[static_cast<size_t>(seat)] : "seat " + std::to_string(seat + 1);
    }
}
