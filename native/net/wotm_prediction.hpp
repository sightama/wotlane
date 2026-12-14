// ABOUTME: Rollback's input bookkeeping and window: the predictions each frame ran on and the first wrong one once the real inputs
// ABOUTME: arrive, and how many frames a PC can afford to run past its newest confirmed input (from its measured frame costs).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

#include "wotm_lockstep.hpp"
#include "wotm_net_proto.hpp"

namespace wotm_net
{
    // The predictions frames ran on, per (frame, player): a remote input that hadn't arrived is predicted as that player's newest
    // confirmed input. Once the real one arrives, a right prediction is dropped and the first wrong one names the frame a rollback
    // starts from; that one and every later one are dropped too, since the redo records the frames again.
    class PredictedInputs
    {
    public:
        static constexpr uint32_t kNone = 0xFFFFFFFFu;

        // frame `frame` read `used` for `player` before that input arrived. The game reads the pad twice per frame: the first record of
        // a (frame, player) is what the frame used
        void predicted(uint32_t frame, int player, const PadState &used) { used_.emplace(std::make_pair(frame, player), used); }

        // true with the prediction the frame already ran on for that player: its later reads must use the same input
        bool used(uint32_t frame, int player, PadState &s) const
        {
            const auto it = used_.find({frame, player});
            if (it == used_.end())
                return false;
            s = it->second;
            return true;
        }

        // `arrived(player, frame, state)`: true with the real input when it has arrived. Drops the right predictions and returns the
        // first frame with a wrong one (kNone: none), whose predictions and every later one are dropped too (the rollback redoes them)
        template <class Arrived> uint32_t firstWrong(const Arrived &arrived)
        {
            const Wrong w = check(arrived);
            if (w.frame != kNone)
                dropFrom(w.frame);
            return w.frame;
        }

        // The first frame with a wrong prediction among the inputs that arrived (frame kNone: none), and whether a wrong one differs in
        // its buttons (a press or a release: what a player sees as an action). The right ones before the first wrong one are dropped; the
        // wrong ones stay until the rollback that corrects them drops them (dropFrom), so a correction of the sticks and the mouse may
        // wait (correctNow) and the frames stay unconfirmed until then
        struct Wrong
        {
            uint32_t frame = kNone;
            bool buttons = false;
        };
        template <class Arrived> Wrong check(const Arrived &arrived)
        {
            Wrong w;
            for (auto it = used_.begin(); it != used_.end();)
            {
                PadState real;
                if (!arrived(it->first.second, it->first.first, real))
                {
                    ++it;
                    continue;
                }
                if (real == it->second)
                {
                    it = w.frame == kNone ? used_.erase(it) : std::next(it);
                    continue;
                }
                if (w.frame == kNone)
                    w.frame = it->first.first;
                w.buttons = w.buttons || real.buttons != it->second.buttons;
                ++it;
            }
            return w;
        }

        // a rollback redoes the frames from `frame` on: their predictions go (the redo records them anew)
        void dropFrom(uint32_t frame) { used_.erase(used_.lower_bound({frame, -1}), used_.end()); }

        // the oldest frame that ran on a prediction not yet checked (kNone: none)
        uint32_t oldest() const { return used_.empty() ? kNone : used_.begin()->first.first; }
        bool empty() const { return used_.empty(); }

        // a barrier (stage load): nothing before it can be rolled back
        void clear() { used_.clear(); }

    private:
        std::map<std::pair<uint32_t, int>, PadState> used_;
    };

    // A frame's costs on the game thread (ms): the frame as played (without its pacing wait), a snapshot saved and restored, and a
    // frame redone by a rollback; `changes`, the share of frames where some other player's input differs from its previous frame (1
    // until measured: a rollback at every frame), and `buttons`, the share where its buttons did (1 until measured: every change a button)
    struct FrameCosts
    {
        double played = 0, save = 0, restore = 0, redo = 0, changes = 1, buttons = 1;
    };

    // The share of the frame a PC may fill on average: a rollback frame that runs long is absorbed by the next one's slack, but frames
    // that keep running long slow the whole match. One rollback frame may take up to kWindowWorstShare frames (the next one's slack)
    constexpr double kWindowBudgetShare = 0.9;
    constexpr double kWindowWorstShare = 1.8;

    // The most frames w (up to `cap`) a PC can afford to run past its newest confirmed input. A prediction (the newest input repeated)
    // goes wrong when an input changes, so with w frames predicted about min(1, w x changes) of the frames roll back: played + save +
    // that share of (restore + w redone frames) must fit kWindowBudgetShare of the frame, and one rollback frame (played + save + restore
    // + w redone frames) kWindowWorstShare. A remote player moving a stick or the mouse changes nearly every frame: a rollback at each.
    // With the corrections of sticks and mice waiting `defer` frames (correctNow), a changed button still rolls back at once (min(1, w x
    // buttons) of the frames, w frames deep), and the frames wrong only in the sticks roll back once in `defer`, defer - 1 frames deeper
    inline uint32_t affordableWindow(const FrameCosts &c, double frameMs, uint32_t cap, uint32_t defer = 1)
    {
        uint32_t w = 0;
        const double buttons = std::clamp(c.buttons, 0.0, std::max(0.0, c.changes)), sticks = std::max(0.0, c.changes) - buttons;
        const bool waits = defer > 1u && sticks > 0.0;
        for (uint32_t n = 1; n <= cap; ++n)
        {
            const double base = c.played + c.save, rollback = c.restore + n * c.redo;
            double mean = base + std::min(1.0, n * std::max(0.0, c.changes)) * rollback, worst = base + rollback;
            if (waits)
            {
                const double atOnce = std::min(1.0, n * buttons), deep = rollback + (defer - 1u) * c.redo;
                mean = base + atOnce * rollback + std::min(1.0 - atOnce, n * sticks) / defer * deep;
                worst = base + deep;
            }
            if (mean > kWindowBudgetShare * frameMs || worst > kWindowWorstShare * frameMs)
                break;
            w = n;
        }
        return w;
    }

    // Whether the wrong predictions `w` are corrected at this boundary (frame `present`) or may wait (WOTM_ROLLBACK_DEFER, the server's
    // MATCH rbk): a wrong button at once, as everything at a lockstep point (a dialog) or with no wait asked (`defer` 1); wrong only in the
    // sticks, the mouse or the camera settings, once `defer` frames have run since it was first seen (`since`, PredictedInputs::kNone:
    // seen now). A remote monster then drifts a little longer before it snaps back, and one correction covers what several would have
    inline bool correctNow(const PredictedInputs::Wrong &w, uint32_t present, uint32_t since, uint32_t defer, bool lockstep)
    {
        if (lockstep || w.buttons || defer <= 1u)
            return true;
        return since != PredictedInputs::kNone && present + 1u >= since + defer;
    }

    // The most frames a PC may run past its newest confirmed input (0: none, lockstep), from WOTM_ROLLBACK (`env`, nullptr when unset):
    // a number asks for that cap (0 or not a number: none; past the most, the most: proto::kMaxClockWindow on the server clock, where a
    // window lowers only its own delay, proto::kMaxWindow in lockstep, whose delay cut takes no more). Unset, a member that runs the game
    // in a fight on the server clock (`clock`, `seated`) gets kMaxClockWindow, which its measured costs bring down (affordableWindow).
    // Lockstep, a spectator or the server's copy (they predict nothing) and a thin player (it runs no game) get none
    inline uint32_t rollbackCap(const char *env, bool clock, bool seated)
    {
        const int most = clock ? proto::kMaxClockWindow : proto::kMaxWindow;
        if (env && *env)
            return static_cast<uint32_t>(std::clamp(std::atoi(env), 0, most));
        return clock && seated ? proto::kMaxClockWindow : 0u;
    }

    // How many of `wanted` blocks of `bytes` the allocator gives, asked one by one, each given back once counted: the states a device can
    // hold. A device short of memory then runs with a smaller cap, or none, instead of failing at its first save into the last slot (a
    // failed wasm allocation aborts the game)
    template <class Alloc, class Release> uint32_t blocksThatFit(uint32_t wanted, size_t bytes, Alloc alloc, Release release)
    {
        std::vector<void *> got;
        for (uint32_t k = 0; k < wanted; ++k)
        {
            void *p = alloc(bytes);
            if (!p)
                break;
            got.push_back(p);
        }
        for (void *p : got)
            release(p);
        return static_cast<uint32_t>(got.size());
    }

    // The cap a device can hold `states` states for: the ring's cap + 1 + `defer` (a correction that waits `defer` frames goes back
    // defer - 1 frames further, WOTM_ROLLBACK_DEFER) and the one the window's timing uses (0: no room for a window)
    inline uint32_t capThatFits(uint32_t cap, uint32_t states, uint32_t defer = 1)
    {
        const uint32_t kept = 2u + defer;   // the states beyond the cap
        return states > kept ? std::min(cap, states - kept) : 0u;
    }

    // The window a PC declares, from what it can afford each measuring window: down at once (a PC over budget slows the match), up only
    // after kRise windows in a row with room, to the least of them (one quiet window doesn't move it), and after a drop only after
    // kRiseAfterDrop (a device that affords 1, 1 and 0 by turns would otherwise step its delay up and down every 30 s)
    class WindowChooser
    {
    public:
        static constexpr uint32_t kRise = 2, kRiseAfterDrop = 4;

        uint32_t window() const { return window_; }
        uint32_t update(uint32_t affordable)
        {
            if (affordable <= window_)
            {
                if (affordable < window_)
                    needed_ = kRiseAfterDrop;
                window_ = affordable;
                run_ = 0;
                return window_;
            }
            least_ = run_ == 0 ? affordable : std::min(least_, affordable);
            if (++run_ < needed_)
                return window_;
            window_ = least_;
            run_ = 0;
            needed_ = kRise;
            return window_;
        }

    private:
        uint32_t window_ = 0;
        uint32_t run_ = 0;      // windows in a row with room
        uint32_t least_ = 0;    // the least of them could afford
        uint32_t needed_ = kRise;
    };

    // Each frame's cost on the game thread (ms: the frame played and any frames it redid), between the measuring windows: true once the
    // last kFrames average over the frame, where the game falls behind the match's pace, so a window that inputs changing more often than
    // measured made too deep comes down within a second instead of at the next measuring window. Frames between kWindowBudgetShare and the
    // whole frame still keep the pace: the next measuring window lowers that window. One long frame doesn't trip it: each counts
    // kWindowWorstShare frames at most (a stall, such as a garbage collection, is no rollback's cost); after a trip it starts over
    class OverrunWatch
    {
    public:
        static constexpr uint32_t kFrames = 30;

        bool add(double ms, double frameMs)
        {
            ms = std::min(ms, kWindowWorstShare * frameMs);
            costs_.push_back(ms);
            sum_ += ms;
            if (costs_.size() > kFrames)
            {
                sum_ -= costs_.front();
                costs_.pop_front();
            }
            if (costs_.size() < kFrames || sum_ / kFrames <= frameMs)
                return false;
            clear();
            return true;
        }
        void clear()
        {
            costs_.clear();
            sum_ = 0;
        }

    private:
        std::deque<double> costs_;
        double sum_ = 0;
    };
}
