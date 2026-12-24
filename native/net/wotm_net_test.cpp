// ABOUTME: Netcode tests without the game: the input timeline (lockstep), message encoding, and a real ENet server and client
// ABOUTME: on localhost. Exits with 0 if everything passes; each failure prints the file, line and expression.
#include "wotm_camsettings.hpp"
#include "wotm_child_process.hpp"
#include "wotm_copy_host.hpp"
#include "wotm_confighash.hpp"
#include "wotm_lockstep.hpp"
#include "wotm_net_clock.hpp"
#include "wotm_net_scenezip.hpp"
#include "wotm_net_statezip.hpp"
#include "wotm_net_holdback.hpp"
#include "wotm_net_judging.hpp"
#include "wotm_net_rttgate.hpp"
#include "wotm_net_quorum.hpp"
#include "wotm_net_load.hpp"
#include "wotm_net_pacewatch.hpp"
#include "wotm_prediction.hpp"
#include "wotm_promote.hpp"
#include "wotm_repair.hpp"
#include "wotm_monsters.hpp"
#include "wotm_lobby_client.hpp"
#include "wotm_net_client.hpp"
#include "wotm_net_diag.hpp"
#include "wotm_net_master.hpp"
#include "wotm_net_proto.hpp"
#include "wotm_net_server.hpp"
#include "wotm_net_socket.hpp"
#include "wotm_net_visitors.hpp"
#include "wotm_net_voice.hpp"
#include "wotm_net_ws.hpp"
#include "wotm_world_stages.hpp"
#include "wotm_net_wslink.hpp"

#include <enet/enet.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <condition_variable>
#include <mutex>
#if defined(__APPLE__)
#include <mach-o/dyld.h>   // _NSGetExecutablePath (selfPath)
#endif
#include <limits>
#include <thread>
#include <functional>
#include <string>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <unistd.h>
#else
#include <windows.h>   // CreateFileW (claimPort)
#endif

namespace
{
    int g_failures = 0, g_checks = 0;

#define CHECK(expr)                                                                                                                  \
    do                                                                                                                               \
    {                                                                                                                                \
        ++g_checks;                                                                                                                  \
        if (!(expr))                                                                                                                 \
        {                                                                                                                            \
            ++g_failures;                                                                                                            \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #expr);                                                          \
        }                                                                                                                            \
    } while (0)

    struct Test
    {
        const char *name;
        std::function<void()> run;
    };
    std::vector<Test> &tests()
    {
        static std::vector<Test> t;
        return t;
    }
    struct Register
    {
        Register(const char *name, std::function<void()> run) { tests().push_back({name, std::move(run)}); }
    };
#define TEST(name)                                                                                                                   \
    void name();                                                                                                                     \
    Register reg_##name(#name, name);                                                                                                \
    void name()

    using wotm_net::InputTimeline;
    using wotm_net::PadState;

    PadState pressed(uint16_t mask)
    {
        PadState s;
        s.buttons = static_cast<uint16_t>(0xFFFFu & ~mask);
        return s;
    }

    // ---- holding the match back (wotm_net_holdback.hpp) ----

    // feeds `secs` of 100 ms samples: the match frame advances `fps` a second; `behind[i]` frames behind for each player; returns the first
    // drop decided (or a decision with slot -1)
    wotm_net::Holdback::Decision runHoldback(wotm_net::Holdback &h, double &t, uint32_t &frame, double secs, double fps,
                                             const std::vector<uint32_t> &behind, const std::vector<bool> &away, int hz = 60,
                                             const std::vector<bool> &active = {})
    {
        double carry = 0;
        for (double end = t + secs; t < end - 1e-9; t += 0.1)
        {
            carry += fps * 0.1;
            frame += static_cast<uint32_t>(carry);
            carry -= static_cast<uint32_t>(carry);
            std::vector<wotm_net::Holdback::Member> ms;
            for (size_t i = 0; i < behind.size(); ++i)
                ms.push_back({behind[i], away[i], active.empty() || active[i]});
            const auto d = h.update(t, frame, hz, ms);
            if (d.slot >= 0)
                return d;
        }
        return {};
    }

    // ---- The server clock: a seat's proposals and the seal (docs/investigacoes/2026-12-06/server-clock) ----

    wotm_net::PadState pad(uint16_t buttons, int16_t mouseX = 0, uint8_t lx = 0x80u)
    {
        wotm_net::PadState s;
        s.buttons = buttons, s.mouseX = mouseX, s.lx = lx;
        return s;
    }

    // a proposal that came by its frame's seal is what the frame runs on, in order
    TEST(clock_seal_takes_the_proposal_on_time)
    {
        wotm_net::clock::Proposals p;
        p.startAt(3);
        CHECK(p.add(3, {pad(0xFFFEu), pad(0xFFFDu)}, 100) == 2u && p.next() == 5u);
        CHECK(p.seal(3, wotm_net::PadState{}) == pad(0xFFFEu));
        CHECK(p.seal(4, pad(0xFFFEu)) == pad(0xFFFDu));
        CHECK(p.empty());
    }

    // with nothing for the frame, the seat's previous input is repeated with no mouse motion (what every PC predicts)
    TEST(clock_seal_repeats_the_previous_input_with_no_mouse_motion)
    {
        wotm_net::clock::Proposals p;
        p.startAt(3);
        CHECK(p.seal(3, pad(0xFFFEu, 9, 0x10u)) == pad(0xFFFEu, 0, 0x10u));
    }

    // proposals that came after their own frame was sealed land on the next frame sealed, merged: a press in any of them stays
    // pressed (a tap is not lost), the mouse motion is summed, the sticks are the newest's
    TEST(clock_seal_merges_late_proposals_into_the_next_frame)
    {
        wotm_net::clock::Proposals p;
        p.startAt(3);
        CHECK(p.seal(3, wotm_net::PadState{}) == wotm_net::PadState{});   // nothing yet: frames 3 and 4 repeat
        CHECK(p.seal(4, wotm_net::PadState{}) == wotm_net::PadState{});
        CHECK(p.add(3, {pad(0xFFFEu, 2, 0x20u), pad(0xFFFFu, 3, 0x30u), pad(0xFFFBu, 4, 0x40u)}, 100) == 3u);   // 3 and 4 late, 5 on time
        CHECK(p.seal(5, wotm_net::PadState{}) == pad(0xFFFAu, 9, 0x40u));
        CHECK(p.empty());
    }

    // a member may propose only so far ahead of the sealed frames; resends of what arrived count once; a run past a gap is no stream
    TEST(clock_proposals_refuse_the_far_future_resends_and_gaps)
    {
        wotm_net::clock::Proposals p;
        p.startAt(3);
        CHECK(p.add(3, std::vector<wotm_net::PadState>(10, pad(0xFFFEu)), 8) == 5u && p.next() == 8u);
        CHECK(p.add(3, std::vector<wotm_net::PadState>(6, pad(0xFFFDu)), 100) == 1u && p.next() == 9u);
        CHECK(p.seal(3, wotm_net::PadState{}) == pad(0xFFFEu));   // the resend did not replace what arrived first
        CHECK(p.add(12, {pad(0xFFFEu)}, 100) == 0u && p.next() == 9u);
        p.startAt(20);   // a joiner's takeover: nothing before it counts
        CHECK(p.next() == 20u && p.seal(19, pad(0xFFF0u)) == pad(0xFFF0u));
    }

    // the delay is the frame the sample is taken at the end of, plus the member's own round trip (and margin) in frames, less its rollback
    // window, between 1 and 15
    TEST(clock_delay_comes_from_the_own_round_trip_and_window)
    {
        const double f = wotm_net::proto::frameMs(2);
        CHECK(wotm_net::clock::adviseDelay(0, 0, f) == 2u);
        CHECK(wotm_net::clock::adviseDelay(20, 0, f) == 2u);
        CHECK(wotm_net::clock::adviseDelay(60, 0, f) == 3u);
        CHECK(wotm_net::clock::adviseDelay(200, 0, f) == 8u);
        CHECK(wotm_net::clock::adviseDelay(200, 2, f) == 6u);
        CHECK(wotm_net::clock::adviseDelay(60, 3, f) == 1u);
        CHECK(wotm_net::clock::adviseDelay(150, 5, f) == 1u);   // a window of 5 brings a 150 ms member to no delay over offline
        CHECK(wotm_net::clock::adviseDelay(5000, 0, f) == 15u);
    }

    // ServerConfig::clockOwnStart: a member starts at its own delay only when it is lower than the fight's, its round trip has been
    // measured (a browser's reads 0 until its first pong: it would start at the floor) and no delay is forced (--forced-delay wins)
    TEST(clock_own_start_delay_only_when_measured_lower_and_not_forced)
    {
        namespace ck = wotm_net::clock;
        const double f = wotm_net::proto::frameMs(2);
        CHECK(ck::ownStartDelay(true, 3, 4, false, f) == 2u);
        CHECK(ck::ownStartDelay(true, 60, 6, false, f) == 3u);
        CHECK(ck::ownStartDelay(false, 0, 4, false, f) == 0u);    // not measured yet: the fight's
        CHECK(ck::ownStartDelay(true, 3, 4, true, f) == 0u);      // forced: the fight's
        CHECK(ck::ownStartDelay(true, 250, 4, false, f) == 0u);   // its own is no lower
    }

    // the slack: one frame more once more than a twentieth of a window's frames came late; one less once the early ones cover a full
    // window (the oldest at least 7 s old, the newest under a second) whose 5th percentile has more than a frame and the margin to spare.
    // After a change (or restart()) it ignores proposals for kHold, which the member sent before its delay moved, then starts the window
    // over
    TEST(clock_slack_raises_on_lateness_and_lowers_after_a_full_early_window)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int k = 0; k < 12; ++k)   // 12 of the 240 frames of a window at 30 Hz
        {
            s.add(t0 + ms(k * 8), -3.0);
            CHECK(s.change(t0 + ms(k * 8), f) == 0);
        }
        s.add(t0 + ms(100), -1.0);
        CHECK(s.change(t0 + ms(100), f) == 1);
        s.restart(t0 + ms(100));   // the delay moved (Server::pace)
        for (int t = 200; t < 2100; t += 100)   // in flight before the change: not counted
            s.add(t0 + ms(t), -5.0);
        CHECK(s.change(t0 + ms(2100), f) == 0);
        for (int t = 2100; t <= 9100; t += 100)
        {
            s.add(t0 + ms(t), 60.0);
            CHECK(s.change(t0 + ms(t), f) == (t < 9100 ? 0 : -1));   // 7 s of early proposals since the hold ended
        }
        for (int t = 11100; t <= 21000; t += 100)   // a frame's slack (20 ms) on over a twentieth of the window is not enough to come down
        {
            s.add(t0 + ms(t), t < 13000 ? 20.0 : 60.0);
            if (t == 18100 || t == 20000)
                CHECK(s.change(t0 + ms(t), f) == 0);   // the window covered, the 20 ms ones still in it
        }
        CHECK(s.change(t0 + ms(21000), f) == -1);   // they left the window
    }

    // a member steps its delay down a frame at a time (LocalSchedule: 8 frames apart, on frames whose buttons did not change), so after a
    // drop of several frames its proposals keep the old slack until it got there: no further drop until they show it did (their slack
    // fell by the frames dropped), for up to Slack::kWindow plus kHold
    TEST(clock_slack_waits_for_the_member_to_reach_a_drop_before_the_next)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        wotm_net::clock::DelayAdvice a;
        CHECK(a.update(300, 300, 0, f, 0) == 11u);   // a 300 ms round trip
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), 280.0);
        CHECK(a.update(300, 300, 0, f, s, t0 + ms(7000)) == 3u);   // 280 ms spare 8 frames: down to 3
        for (int t = 9100; t <= 16200; t += 100)   // still at 11 in a busy fight past a full window: the old slack goes on
        {
            s.add(t0 + ms(t), 280.0);
            CHECK(a.update(300, 300, 0, f, s, t0 + ms(t)) == 3u);
            CHECK(s.change(t0 + ms(t), f) == 0);
        }
        for (int t = 16300; t <= 40000; t += 100)   // there at last: 280 less 8 frames, 13 ms, no frame to spare: it stays
        {
            s.add(t0 + ms(t), 280.0 - 8 * f);
            CHECK(s.change(t0 + ms(t), f) == 0);
        }
        wotm_net::clock::Slack r;   // a drop of 3 the member reached: the next full window decides as usual
        for (int t = 0; t <= 7000; t += 100)
            r.add(t0 + ms(t), 280.0);
        r.restart(t0 + ms(7000), 3 * f);
        for (int t = 9100; t <= 16100; t += 100)
        {
            r.add(t0 + ms(t), 280.0 - 3 * f);
            CHECK(r.change(t0 + ms(t), f) == (t < 16100 ? 0 : -5));   // 180 ms: 5 more frames to spare, a full window after it got there
        }
    }

    // the reach rule is for drops the slack made: when the delay drops because the member's round trip fell, its proposals keep their
    // slack (the shorter path brings them in sooner by as much), so nothing is waited for and the next full window decides as usual
    TEST(clock_slack_path_drop_waits_for_nothing)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        wotm_net::clock::DelayAdvice a;
        CHECK(a.update(300, 300, 0, f, 0) == 11u);
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), 20.0);
        CHECK(a.update(40, 40, 0, f, s, t0 + ms(7000)) == 3u);   // its round trip fell to 40 ms: down to 3 by the path
        for (int t = 9100; t <= 16100; t += 100)
        {
            s.add(t0 + ms(t), 80.0);
            CHECK(s.change(t0 + ms(t), f) == (t < 16100 ? 0 : -2));   // 80 ms: 2 frames to spare, a full window after the hold
        }
    }

    // a change of the delay while the member has not reached a drop yet moves what it must reach by as much, and keeps waiting: a rise of
    // a frame the slack made adds a frame to it, so the old slack still holds every lowering back
    TEST(clock_slack_change_while_reaching_keeps_waiting)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), 280.0);
        s.restart(t0 + ms(7000), 8 * f);   // down 8: it must reach 280 less 8 frames
        for (int t = 9100; t <= 10000; t += 100)
            s.add(t0 + ms(t), 280.0);
        s.restart(t0 + ms(10000), -f);   // up 1 before it got there: it must reach 280 less 7 frames
        for (int t = 12100; t <= 15000; t += 100)   // still at 11: the old slack goes on
        {
            s.add(t0 + ms(t), 280.0);
            CHECK(s.change(t0 + ms(t), f) == 0);
        }
        int last = 0;
        // there: 280 less 7 frames, 47 ms. Half its last second is there at 15.6 s, and a frame to spare comes off a full window after
        // that second began
        for (int t = 15100; t <= 24000; t += 100)
        {
            s.add(t0 + ms(t), 280.0 - 7 * f);
            last = s.change(t0 + ms(t), f);
            if (t < 21600)
                CHECK(last == 0);
        }
        CHECK(last == -1);
    }

    // one proposal at the slack a drop leads to is not the member getting there (jitter): it takes a full second of them
    TEST(clock_slack_reach_takes_a_second_of_proposals)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), 280.0);
        s.restart(t0 + ms(7000), 7 * f);   // down 7: at 280 less 7 frames, 47 ms, it has a frame to spare
        s.add(t0 + ms(9100), 280.0 - 7 * f);   // a jittered one
        CHECK(s.change(t0 + ms(9100), f) == 0);
        for (int t = 9200; t < 17000; t += 100)   // the rest still at the old slack, as long as the gate waits
        {
            s.add(t0 + ms(t), 280.0);
            CHECK(s.change(t0 + ms(t), f) == 0);
        }
        wotm_net::clock::Slack q;   // nor is one proposal after a pause: the second needs a quarter of its frames' proposals
        for (int t = 0; t <= 7000; t += 100)
            q.add(t0 + ms(t), 280.0);
        q.restart(t0 + ms(7000), 7 * f);
        q.add(t0 + ms(9100), 280.0 - 7 * f);
        CHECK(q.change(t0 + ms(10100), f) == 0);
        for (int t = 10200; t < 17000; t += 100)
        {
            q.add(t0 + ms(t), 280.0);
            CHECK(q.change(t0 + ms(t), f) == 0);
        }
    }

    // the gate waits at most Slack::kWindow plus kHold after the drop: a member whose slack rose meanwhile by half a frame or more (its
    // round trip fell a little, its device calmed down) never shows the target, and its delay must not stay high for the rest of the
    // fight. A wrong lowering when it was only slow to get there is undone by the late share
    TEST(clock_slack_reach_gate_gives_up_after_a_window_and_the_hold)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), 280.0);
        s.restart(t0 + ms(7000), 8 * f);   // down 8: it must reach 280 less 8 frames, 13 ms
        for (int t = 9100; t <= 17000; t += 100)   // it got there, and 40 ms better: 53 ms, a frame to spare
        {
            s.add(t0 + ms(t), 280.0 - 8 * f + 40.0);
            CHECK(s.change(t0 + ms(t), f) == (t < 17000 ? 0 : -1));
        }
        wotm_net::clock::Slack r;   // a change while it waits does not extend the wait
        for (int t = 0; t <= 7000; t += 100)
            r.add(t0 + ms(t), 280.0);
        r.restart(t0 + ms(7000), 8 * f);
        r.restart(t0 + ms(9500), -f);   // up 1: the window starts over after the hold, the gate still gives up at 17 s
        for (int t = 11500; t <= 18500; t += 100)   // never there: the window is full at 18.5 s
        {
            r.add(t0 + ms(t), 280.0);
            CHECK(r.change(t0 + ms(t), f) == (t < 18500 ? 0 : -8));
        }
    }

    // a frame the slack adds while the member has not reached a drop moves the target, even when its path fell in the same step (the
    // path's change brings its proposals in sooner by as much: the slack's frame is all their slack moves by)
    TEST(clock_slack_rise_with_a_path_drop_while_reaching_moves_the_target)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        wotm_net::clock::DelayAdvice a;
        CHECK(a.update(300, 300, 0, f, 0) == 11u);
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), 280.0);
        CHECK(a.update(300, 300, 0, f, s, t0 + ms(7000)) == 3u);   // down 8 by the slack: it must reach 280 less 8 frames
        for (int t = 9100; t <= 10500; t += 100)
            s.add(t0 + ms(t), t <= 9200 ? 280.0 : -1.0);   // late ones: the slack adds a frame
        CHECK(a.update(200, 200, 0, f, s, t0 + ms(10500)) == 1u);   // and its round trip fell to 200 ms (8 frames) in the same step
        int last = 0;
        for (int t = 12600; t <= 22000; t += 100)   // it got to 280 less 7 frames: a frame to spare
        {
            s.add(t0 + ms(t), 280.0 - 7 * f);
            last = s.change(t0 + ms(t), f);
        }
        CHECK(last == -1);
    }

    // after a stall the delay comes back down in one step: by as many frames as the window's 1st percentile of proposals could have lost
    // and still been on time with the margin (a member held at 11 frames by a 10 s hitch, its proposals now 280 ms early, drops 8 at once)
    TEST(clock_slack_lowers_by_every_frame_the_whole_window_had_to_spare)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int t = 0; t <= 7000; t += 100)
            s.add(t0 + ms(t), t == 3000 ? 250.0 : 280.0);
        CHECK(s.change(t0 + ms(7000), f) == -7);   // the 1st percentile (of 71 proposals: the least, 250 ms) spares 7 frames and the margin
        double least = 0, median = 0, low = 0, p1 = 0;
        int late = -1, n = 0;
        CHECK(s.summary(least, median, low, late, n, p1) && least == 250.0 && median == 280.0 && low == 280.0 && late == 0 && n == 71 &&
              p1 == 250.0);
        s.add(t0 + ms(7100), -4.0);
        CHECK(s.summary(least, median, low, late, n, p1) && least == -4.0 && late == 1 && n == 72);
        wotm_net::clock::DelayAdvice a;
        CHECK(a.update(40, 40, 0, f, 0) == 3u);
        CHECK(a.update(40, 40, 0, f, 8) == 5u);    // the slack adds two frames at most
        CHECK(a.update(40, 40, 0, f, -1) == 4u);
        CHECK(a.update(40, 40, 0, f, -9) == 1u);   // never under one frame
    }

    // two early proposals at the ends of a long silence are no full window: it takes a quarter of its frames to lower the delay
    TEST(clock_slack_lowers_nothing_on_a_sparse_window)
    {
        using C = wotm_net::clock::Slack::Clock;
        const double f = wotm_net::proto::frameMs(2);
        wotm_net::clock::Slack s;
        const C::time_point t = C::now();
        s.add(t, 60.0);
        s.add(t + std::chrono::milliseconds(7500), 60.0);
        CHECK(s.change(t + std::chrono::milliseconds(7600), f) == 0);
    }

    // the slack's verdict stands until the delay actually moves: one the advice could not apply (held at a bound) is given again, and
    // nothing the member sends meanwhile is ignored
    TEST(clock_slack_holds_nothing_back_until_the_delay_moves)
    {
        using C = wotm_net::clock::Slack::Clock;
        const double f = wotm_net::proto::frameMs(2);
        wotm_net::clock::Slack s;
        const C::time_point t = C::now();
        for (int k = 0; k <= 12; ++k)
            s.add(t + std::chrono::milliseconds(3 * k), -3.0);
        CHECK(s.change(t + std::chrono::milliseconds(40), f) == 1);
        CHECK(s.change(t + std::chrono::milliseconds(80), f) == 1);
        s.add(t + std::chrono::milliseconds(100), -3.0);
        double least = 0, median = 0;
        CHECK(s.summary(least, median) && least == -3.0);
        s.restart(t + std::chrono::milliseconds(120));   // the delay moved
        CHECK(s.change(t + std::chrono::milliseconds(130), f) == 0);
    }

    // the slack's verdict is spent once it moved the bias, even when the path moved the other way and the delay stayed: the slack starts
    // over and the same window does not move it again
    TEST(clock_delay_advice_spends_the_slacks_verdict_once)
    {
        using C = wotm_net::clock::Slack::Clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        wotm_net::clock::DelayAdvice a;
        CHECK(a.update(80, 80, 0, f, s, t0) == 4u);   // its first delay: the slack holds what was sent before it
        for (int t = 2100; t <= 9100; t += 100)        // then a full window of early proposals
            s.add(t0 + ms(t), 60.0);
        CHECK(a.update(110, 110, 0, f, s, t0 + ms(9100)) == 4u);   // the path's 5 frames, the slack's -1
        CHECK(a.bias() == -1);
        s.add(t0 + ms(9200), 60.0);
        CHECK(a.update(110, 110, 0, f, s, t0 + ms(9200)) == 4u);   // not counted twice
        CHECK(a.bias() == -1);
    }

    // a member that stopped sending says nothing about its delay: an old sample alone, or a quiet window, lowers nothing
    TEST(clock_slack_lowers_nothing_on_silence)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        s.add(t0, 60.0);
        CHECK(s.change(t0 + ms(8500), f) == 0);
        s.add(t0 + ms(8600), 60.0);
        CHECK(s.change(t0 + ms(8600), f) == 0);   // one sample in the window is not a window of them
        wotm_net::clock::Slack quiet;
        for (int t = 0; t <= 8100; t += 100)
            quiet.add(t0 + ms(t), 60.0);
        CHECK(quiet.change(t0 + ms(12000), f) == 0);   // nothing for 4 s: the member stopped, its delay stays
    }

    // the advice: the own path rises at once and falls only with a fifth of a frame to spare (a round trip that dithers on a frame
    // boundary does not move it back and forth), and the slack's bias stays between what the floor of 1 allows and 2 frames, so it
    // cannot wind up
    TEST(clock_delay_advice_has_hysteresis_and_a_bounded_bias)
    {
        const double f = wotm_net::proto::frameMs(2);
        wotm_net::clock::DelayAdvice a;
        CHECK(a.update(29, 29, 0, f, 0) == 3u);   // the sample's frame plus (29 + 5) / 33.3, which needs 2 frames
        CHECK(a.update(28, 27, 0, f, 0) == 3u);   // 28 + 5 would fit 1, but not with the fall margin
        CHECK(a.update(29, 29, 0, f, 0) == 3u);
        CHECK(a.update(20, 18, 0, f, 0) == 2u);
        for (int k = 0; k < 20; ++k)
            CHECK(a.update(20, 18, 2, f, -1) == 1u);   // early again and again at the floor: the bias stays at what the floor allows
        CHECK(a.update(200, 200, 0, f, 0) == 8u);      // the path rises: no bias held under it
        wotm_net::clock::DelayAdvice b;
        CHECK(b.update(20, 20, 0, f, 0) == 2u);
        CHECK(b.update(100, 100, 0, f, 1) == 5u);   // late while the round trip rose from 20 to 100 ms: the path's 5 frames, no bias on top
        CHECK(b.bias() == 0);
        wotm_net::clock::DelayAdvice c;   // its first figures: lateness then is no rise of a path it had, so it counts
        CHECK(c.update(20, 20, 0, f, 1) == 3u);
        for (int k = 0; k < 20; ++k)
            a.update(200, 200, 0, f, +1);
        CHECK(a.update(200, 200, 0, f, 0) == 10u);    // the path's 8 frames and the slack's 2
        CHECK(a.update(20, 18, 0, f, 0) == 4u);       // the bias wound no further than its 2 frames
    }

    // a member late on a few frames (a phone's network hiccups) keeps its delay: a later press costs that press a frame, a frame of delay
    // costs every press. Only lateness on more than a twentieth of a window's frames raises it
    TEST(clock_slack_raises_nothing_on_a_few_late_proposals_in_a_window)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int k = 0; k < 240; ++k)   // a full window at 30 Hz, its frames mostly 30 ms early (no frame to spare) and every twentieth one late
            s.add(t0 + ms(33 * k), k % 20 == 7 ? -12.0 : 30.0);
        CHECK(s.change(t0 + ms(33 * 239), f) == 0);
        s.add(t0 + ms(33 * 240), -5.0);   // the 13th late one in the window
        CHECK(s.change(t0 + ms(33 * 240), f) == 1);
    }

    // a member's game keeps the sealed frames' pace while its clock lag (the frames it trails them, by its proposals) stays within its
    // delay plus its window and is not growing: a game behind (a slow stage load, a hitch, a background tab) or slipping behind (just
    // under real time) makes late proposals that no delay brings in time, so they are no slack
    TEST(clock_pace_keeps_a_steady_game_and_not_one_behind_or_slipping)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const C::time_point t0 = C::now();
        wotm_net::clock::Pace steady, jitter, slipping, behind, young;
        for (int t = 0; t <= 3500; t += 33)
        {
            steady.add(t0 + ms(t), 2);
            jitter.add(t0 + ms(t), (t / 33) % 4 == 3 ? 4 : 1);   // a late one now and then (the path), its lag back at once
            slipping.add(t0 + ms(t), 1 + t / 1200);              // a frame more every 1.2 s: a game at 97% of real time
        }
        CHECK(steady.keeping(t0 + ms(3500), 3, 0));
        CHECK(jitter.keeping(t0 + ms(3500), 4, 0));
        CHECK(!slipping.keeping(t0 + ms(3500), 6, 0));
        CHECK(!steady.keeping(t0 + ms(3500), 1, 0));    // a lag of 2 past a delay of 1: behind
        CHECK(steady.keeping(t0 + ms(3500), 1, 1));     // a window of 1 lets it run a frame further
        behind.add(t0, 146);                            // a page that loaded the stage 4.9 s late
        CHECK(!behind.keeping(t0, 4, 0));
        young.add(t0, 3);                               // one figure: nothing to compare with, and within its delay
        CHECK(young.keeping(t0, 3, 0));
    }

    // after its delay changed a member gets there a frame at a time (LocalSchedule, on quiet frames: many seconds in a busy fight), and
    // until then its lag by the new delay reads off by the frames it has to go: after a drop of 6 it reads 6 lower and climbs back a frame
    // every 1.5 s, which is no slip (its proposals still count as slack, so the late share can still raise its delay); after a rise of 3
    // it reads 3 higher and comes back down. A slip once it got there still shows
    TEST(clock_pace_reads_no_slip_while_a_member_gets_to_a_new_delay)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const C::time_point t0 = C::now();
        wotm_net::clock::Pace drop, rise;
        for (int t = 0; t <= 4000; t += 33)
            drop.add(t0 + ms(t), 1), rise.add(t0 + ms(t), 1);
        drop.restart(t0 + ms(4000));
        rise.restart(t0 + ms(4000));
        bool kept = true;
        int t = 4033;
        for (; t <= 4000 + 6 * 1500 + 4000; t += 33)   // 9 s of stepping down, then 4 s there
        {
            drop.add(t0 + ms(t), 1 - std::max(0, 6 - (t - 4000) / 1500));
            rise.add(t0 + ms(t), 1 + std::max(0, 3 - (t - 4000) / 1500));
            kept = kept && drop.keeping(t0 + ms(t), 8, 0) && rise.keeping(t0 + ms(t), 8, 0);
        }
        CHECK(kept);
        for (const int end = t + 1500; t <= end; t += 33)   // now a frame of slip every half second
            drop.add(t0 + ms(t), 1 + (t - (end - 1500)) / 500);
        CHECK(!drop.keeping(t0 + ms(t - 33), 8, 0));
    }

    // a slip shows before the history holds a kSpan: from the fight's first seconds (the history starts at the warmup) and from just
    // after a change of delay (it starts over), measured over the history there is once it holds two kRecent. A game that slows down
    // there is late within half a second, so waiting for a full kSpan would count those proposals as slack
    TEST(clock_pace_sees_a_slip_before_its_history_holds_a_span)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const C::time_point t0 = C::now();
        wotm_net::clock::Pace start, steady, jitter, young, changed;
        for (int t = 0; t <= 2475; t += 33)
        {
            start.add(t0 + ms(t), t < 1000 ? 1 : 1 + (t - 1000) / 500);   // a second at its pace, then a frame of slip every half second
            steady.add(t0 + ms(t), 1);
            jitter.add(t0 + ms(t), (t / 33) % 4 == 3 ? 3 : 1);
        }
        CHECK(!start.keeping(t0 + ms(2475), 8, 0));
        CHECK(steady.keeping(t0 + ms(2475), 8, 0));
        CHECK(jitter.keeping(t0 + ms(2475), 8, 0));
        for (int t = 0; t <= 900; t += 33)   // under two kRecent: too young to measure, and within its delay
            young.add(t0 + ms(t), 1 + t / 300);
        CHECK(young.keeping(t0 + ms(900), 8, 0));

        for (int t = 0; t <= 4000; t += 33)
            changed.add(t0 + ms(t), 1);
        changed.restart(t0 + ms(4000));   // a rise of its delay it already got to: the lag reads as before
        for (int t = 4033; t <= 6475; t += 33)
            changed.add(t0 + ms(t), t < 5000 ? 1 : 1 + (t - 5000) / 500);
        CHECK(!changed.keeping(t0 + ms(6475), 8, 0));
    }

    // clock::RateWatch (#124): a game that cannot hold the clock's rate has its least lag of each second rising, second after second; a
    // hitch (a stage load, a pause of the page) steps it up once, a path's jitter moves it both ways, and a stop adds nothing at all
    TEST(clock_rate_watch_tells_a_game_too_slow_from_a_hitch)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const C::time_point t0 = C::now();
        auto feed = [&](wotm_net::clock::RateWatch &w, int toMs, const std::function<int(int)> &lagAt, int fromMs = 0) {
            for (int t = fromMs; t <= toMs; t += 17)
                w.add(t0 + ms(t), lagAt(t));
        };
        wotm_net::clock::RateWatch slow, slowShort, slight, hitch, jitter, steady, stopped;
        feed(slow, 6100, [](int t) { return 2 + t / 100; });          // 50 fps against 60: 10 frames more every second
        CHECK(slow.fallingBehind());
        feed(slowShort, 4100, [](int t) { return 2 + t / 100; });     // the same for 4 s: 3 rises, not yet 5
        CHECK(!slowShort.fallingBehind());
        feed(slight, 6100, [](int t) { return 2 + t / 500; });       // 58 fps: 5 rises of 2, 10 frames in all, under 15
        CHECK(!slight.fallingBehind());
        feed(slight, 9100, [](int t) { return 2 + t / 500; }, 6117);   // ... which it reaches 3 s later
        CHECK(slight.fallingBehind());
        feed(hitch, 8100, [](int t) { return t < 3000 ? 2 : 40; });    // one step up of 38 frames, then flat
        CHECK(!hitch.fallingBehind());
        feed(jitter, 8100, [](int t) { return 2 + (t / 17) % 5; });    // a late proposal now and then, back at once
        CHECK(!jitter.fallingBehind());
        feed(steady, 8100, [](int) { return 2; });
        CHECK(!steady.fallingBehind());
        for (int t = 0; t <= 2000; t += 17)   // a stop of 6 s (nothing proposed), then the catch-up: its lag falls
            stopped.add(t0 + ms(t), 2);
        for (int t = 8000; t <= 12000; t += 17)
            stopped.add(t0 + ms(t), std::max(2, 360 - (t - 8000) / 5));
        CHECK(!stopped.fallingBehind());
        slow.restart();   // the member's delay changed: its lag reads off by the change, so the rises count again from there
        CHECK(!slow.fallingBehind());
        // a short slow spell (4 s at 50 fps, 3 rises), a stop of 5 s with nothing proposed, then the catch-up: the rises before the stop
        // do not carry across it (#599 review)
        wotm_net::clock::RateWatch spell;
        feed(spell, 4200, [](int t) { return 2 + t / 100; });
        feed(spell, 11200, [](int t) { return std::max(2, 342 - (t - 9200) / 17); }, 9200);
        CHECK(!spell.fallingBehind());
        // a stop just under 2 s right after a window opened (#599 reviews): it is a stop all the same (a gap of a window or more since the
        // last proposal), so the four small rises before it and the catch-up after it make no switch. Fed every 17 ms as a game proposes:
        // a frame more each second for 5 s (windows closing at 2, 3, 4, 5, 6: four rises), a window opened at 5015 ms, nothing for 1.9 s,
        // then the 114 frames sealed meanwhile caught up at 60 a second. Checked at 8.2 s, before a later window could clear a wrong rise
        wotm_net::clock::RateWatch shortStop;
        feed(shortStop, 5015, [](int t) { return 2 + t / 1000; });
        feed(shortStop, 8200, [](int t) { return std::max(2, 121 - (t - 6915) / 17); }, 6915);
        CHECK(!shortStop.fallingBehind());
    }

    // the fall goes by the window's 1st percentile of slack, not its least: one late outlier in a window of early proposals (a phone's
    // network hiccup) no longer holds a delay that a burst raised
    TEST(clock_slack_lowers_past_one_outlier_in_the_window)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        for (int t = 0; t <= 7000; t += 33)
            s.add(t0 + ms(t), t == 3003 ? 10.0 : 280.0);
        CHECK(s.change(t0 + ms(7000), f) == -8);   // 280 ms spares 8 frames and the margin; the 10 ms one is under the 1st percentile (of 213)
        double least = 0, median = 0, low = 0, p1 = 0;
        int late = 0, n = 0;
        CHECK(s.summary(least, median, low, late, n, p1) && least == 10.0 && p1 == 280.0);
    }

    // late proposals scattered around the rise's share (one in 18 on average, 3 to 8 percent of a window, each 10 ms late) raise the delay
    // once and then hold it: the fall leaves fewer late than the rise needs, so a window with a few less outliers takes nothing off that
    // the next window's would put back (10 minutes of a member re-advised every 500 ms, like Server::pace)
    TEST(clock_slack_holds_through_scattered_late_proposals)
    {
        using C = std::chrono::steady_clock;
        using ms = std::chrono::milliseconds;
        const double f = wotm_net::proto::frameMs(2);
        const C::time_point t0 = C::now();
        wotm_net::clock::Slack s;
        wotm_net::clock::DelayAdvice a;
        const uint32_t first = a.update(60, 60, 0, f, s, t0);
        uint32_t delay = first, changes = 0, x = 12345;
        for (int k = 1; k <= 18000; ++k)   // 10 minutes at 30 Hz
        {
            const C::time_point now = t0 + ms(static_cast<int64_t>(k * f));
            x = x * 1103515245u + 12345u;
            const bool late = (x >> 16) % 1000u < 55u;
            const double more = (static_cast<double>(delay) - first) * f;   // what a frame more of delay brings its proposals in sooner by
            s.add(now, (late ? -10.0 : 25.0) + more);
            if (k % 15 == 0)
            {
                const uint32_t d = a.update(60, 60, 0, f, s, now);
                changes += d != delay ? 1u : 0u;
                delay = d;
            }
        }
        CHECK(changes >= 1 && changes <= 3);
    }


    // ---- Quorum on a state hash mismatch ----

    using Vote = wotm_net::quorum::Vote;

    // every member's state agrees: nothing happens
    TEST(quorum_agreement_ends_nothing_and_takes_nobody_out)
    {
        const auto v = wotm_net::quorum::judge({{0, 7}, {1, 7}, {2, 7}});
        CHECK(!v.endAll && v.out.empty());
    }

    // one member differs from a strict majority: only that one is taken out; the reference is a member of the majority
    TEST(quorum_takes_out_the_one_whose_state_differs_from_the_majority)
    {
        const auto v = wotm_net::quorum::judge({{0, 7}, {1, 8}, {2, 7}});
        CHECK(!v.endAll && v.out == std::vector<int>{1});
        CHECK(v.reference == 0 || v.reference == 2);
        const auto v4 = wotm_net::quorum::judge({{0, 5}, {1, 5}, {2, 5}, {3, 9}});
        CHECK(!v4.endAll && v4.out == std::vector<int>{3});
        // two members that each differ from a majority of three are both taken out
        const auto v5 = wotm_net::quorum::judge({{0, 1}, {1, 2}, {2, 1}, {3, 3}, {4, 1}});
        CHECK(!v5.endAll && v5.out == (std::vector<int>{1, 3}));
        CHECK(v5.reference == 0 || v5.reference == 2 || v5.reference == 4);
    }

    // Ties end the match for everyone, as before: two players who disagree (nothing says which one is right), two against two, or no
    // hash held by more than half of the members
    TEST(quorum_ends_the_match_for_everyone_on_a_tie)
    {
        const auto two = wotm_net::quorum::judge({{0, 7}, {1, 8}});
        CHECK(two.endAll && two.out.empty());
        CHECK(wotm_net::quorum::judge({{0, 1}, {1, 1}, {2, 2}, {3, 2}}).endAll);
        CHECK(wotm_net::quorum::judge({{0, 1}, {1, 2}, {2, 3}}).endAll);
        CHECK(wotm_net::quorum::judge({{0, 1}, {1, 1}, {2, 2}, {3, 3}}).endAll);   // 2 of 4 is not more than half
        CHECK(!wotm_net::quorum::judge({{0, 4}}).endAll);   // one member left: nothing to compare
        CHECK(!wotm_net::quorum::judge({}).endAll);
    }

    // the hash a strict majority holds is named (drop-in compares a joiner's state with it); a tie or no members names none
    TEST(quorum_names_the_majority_hash)
    {
        const auto all = wotm_net::quorum::judge({{0, 7}, {1, 7}, {2, 7}});
        CHECK(all.hasMajority && all.majority == 7);
        const auto most = wotm_net::quorum::judge({{0, 5}, {1, 9}, {2, 5}});
        CHECK(most.hasMajority && most.majority == 5);
        CHECK(wotm_net::quorum::judge({{0, 4}}).hasMajority);
        CHECK(!wotm_net::quorum::judge({{0, 7}, {1, 8}}).hasMajority);
        CHECK(!wotm_net::quorum::judge({}).hasMajority);
    }

    // The server's own copy of the fight (the referee) decides whenever a member holds its hash: every member that differs is out,
    // whatever the count, so a disagreement of two, two against two, or a majority against the referee no longer ends the match
    TEST(quorum_referee_decides_whenever_a_member_agrees_with_it)
    {
        const auto two = wotm_net::quorum::judge({{0, 7}, {1, 8}}, uint64_t{8});
        CHECK(!two.endAll && !two.refereeOut && two.out == std::vector<int>{0} && two.reference == 1);
        CHECK(two.hasMajority && two.majority == 8);
        const auto tie = wotm_net::quorum::judge({{0, 1}, {1, 1}, {2, 2}, {3, 2}}, uint64_t{1});
        CHECK(!tie.endAll && tie.out == (std::vector<int>{2, 3}) && (tie.reference == 0 || tie.reference == 1) && tie.majority == 1);
        const auto against = wotm_net::quorum::judge({{0, 5}, {1, 5}, {2, 9}}, uint64_t{9});   // the referee over a majority
        CHECK(!against.endAll && against.out == (std::vector<int>{0, 1}) && against.reference == 2 && against.majority == 9);
        const auto all = wotm_net::quorum::judge({{0, 3}, {1, 3}}, uint64_t{3});
        CHECK(!all.endAll && !all.refereeOut && all.out.empty() && all.hasMajority && all.majority == 3);
    }

    // a referee no member agrees with is the one out (a bug of its own, or a platform's bits): the verdict is the members' quorum, as
    // without it
    TEST(quorum_referee_alone_against_every_member_is_the_one_out)
    {
        const auto v = wotm_net::quorum::judge({{0, 7}, {1, 7}, {2, 8}}, uint64_t{9});
        CHECK(v.refereeOut && !v.endAll && v.out == std::vector<int>{2} && v.majority == 7);
        const auto one = wotm_net::quorum::judge({{0, 4}}, uint64_t{5});   // one member: it plays on, the referee is out
        CHECK(one.refereeOut && !one.endAll && one.out.empty() && one.hasMajority && one.majority == 4);
        const auto tie = wotm_net::quorum::judge({{0, 7}, {1, 8}}, uint64_t{9});
        CHECK(tie.refereeOut && tie.endAll);
        const auto none = wotm_net::quorum::judge({{0, 7}, {1, 7}}, std::nullopt);   // no referee: today's quorum
        CHECK(!none.refereeOut && none.hasMajority && none.out.empty());
        CHECK(!wotm_net::quorum::judge({}, uint64_t{1}).refereeOut);   // nobody to compare it with
    }

    // the one everyone waits on, with the match's pace under 80% of its rate for 15 s after the first 10 s, is named
    TEST(holdback_names_the_member_everyone_waits_on)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runHoldback(h, t, frame, 10, 30, {0, 0, 3}, {false, false, false}).slot < 0);   // the first 10 s don't count
        CHECK(runHoldback(h, t, frame, 14, 30, {0, 0, 3}, {false, false, false}).slot < 0);   // 14 s of slow pace: not yet
        const auto d = runHoldback(h, t, frame, 2, 30, {0, 0, 3}, {false, false, false});
        CHECK(d.slot == 2 && d.reason == wotm_net::Holdback::Reason::Slow);
    }

    // on a short input delay the one waited on trails by about one frame, and only some of the time: it is still named when it is
    // the one alone at the back in most samples
    TEST(holdback_names_the_bottleneck_on_a_one_frame_delay)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        wotm_net::Holdback::Decision d;
        for (int i = 0; i < 400 && d.slot < 0; ++i)   // 40 s: behind 1 in 7 samples of 10, level in the rest
            d = runHoldback(h, t, frame, 0.1, 10, {0, 0, i % 10 < 7 ? 1u : 0u}, {false, false, false});
        CHECK(d.slot == 2 && d.reason == wotm_net::Holdback::Reason::Slow);
    }

    // the server samples every 100 ms or a little more: the window still fills
    TEST(holdback_window_fills_with_uneven_sampling)
    {
        wotm_net::Holdback h;
        uint32_t frame = 0;
        wotm_net::Holdback::Decision d;
        for (double t = 0; t < 40 && d.slot < 0; t += 0.107)
        {
            frame += 1;
            d = h.update(t, frame, 60, {{0, false, true}, {0, false, true}, {2, false, true}});
        }
        CHECK(d.slot == 2);
    }

    // a page still loading the stage after the start holds every frame back, but it isn't slow: the grace counts from the first frame
    // the match plays
    TEST(holdback_waits_for_the_match_to_move_before_judging)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 3;   // the start delay's neutral frames, then nothing until the last page has loaded
        CHECK(runHoldback(h, t, frame, 40, 0, {0, 0, 3}, {false, false, false}).slot < 0);
        CHECK(runHoldback(h, t, frame, 20, 60, {0, 0, 0}, {false, false, false}).slot < 0);
    }

    // a member on a longer path to the server trails by its extra one-way time in frames even on a healthy device: that much is not
    // counted against it (so a whole match slowed by something else doesn't name the highest ping)
    // The round trips the delay advice takes from a WebSocket that carried a state transfer (#590): none from when it carries part of
    // one; the first pong of a ping sent after the last part moves the end to when it came back, and the next pong of a ping sent after
    // that opens the gate; then every one. Never carried: every one
    TEST(rtt_gate_counts_after_two_pongs_of_pings_sent_after_the_transfer)
    {
        wotm_net::RttGate g;
        CHECK(g.counts());
        g.pong(0, 10);
        CHECK(g.counts());
        g.carried(100);
        g.carried(400);       // the last part
        CHECK(!g.counts());
        g.pong(300, 9313);    // its ping waited behind our bytes: ours, however late it comes back
        CHECK(!g.counts());
        g.pong(450, 500);     // the first sent after the end: the end moves to 500
        CHECK(!g.counts());
        g.pong(550, 600);     // sent after the first came back
        CHECK(g.counts());
        g.carried(700);       // a second transfer: none again
        CHECK(!g.counts());
        g.pong(650, 720);
        CHECK(!g.counts());
    }

    // #612 review, finding 1: a link at 1 ms whose pings sent during the transfer are stuck behind our bytes gives no pong for seconds;
    // nothing opens the gate meanwhile, and the stuck ping's pong (9013 ms) does not count when it comes back
    TEST(rtt_gate_a_standing_reading_does_not_open_it_while_a_ping_is_stuck)
    {
        wotm_net::RttGate g;
        g.pong(0, 1);
        g.carried(100);
        g.carried(400);
        CHECK(!g.counts());   // 1 s, 9 s later: no pong, still closed
        g.pong(300, 9313);    // the stuck ping
        CHECK(!g.counts());
    }

    // #612 review round 2: the server pings every 100 ms, so after the last part several pings wait behind the tail of our bytes and
    // come back together, all sent after the end. Only the first of them counts as fresh, and it moves the end to when it came back:
    // the others left before that and stay out; a ping sent after it (the tail drained) opens the gate
    TEST(rtt_gate_pings_queued_behind_the_tail_do_not_open_it)
    {
        wotm_net::RttGate g;
        g.carried(1000);
        g.pong(1100, 3000);
        g.pong(1200, 3000);
        g.pong(1300, 3010);
        CHECK(!g.counts());
        g.pong(3100, 3150);
        CHECK(g.counts());
    }

    // a link that is truly slow is not hidden: the gate never looks at the value, so once a ping sent after the first fresh pong came
    // back comes back too, however long it took, the gate opens, and every one after counts
    TEST(rtt_gate_does_not_hide_a_link_that_is_truly_slow)
    {
        wotm_net::RttGate g;
        g.carried(1000);
        g.pong(1100, 2000);   // sent after the end, back 900 ms later: the end moves to 2000
        g.pong(1200, 2100);   // sent before that: out
        CHECK(!g.counts());
        g.pong(2100, 3000);   // sent after it, 900 ms again
        CHECK(g.counts());
        g.pong(2200, 3100);
        CHECK(g.counts());
    }

    TEST(holdback_latency_frames_are_the_extra_one_way_time)
    {
        CHECK(wotm_net::Holdback::latencyFrames(100, 20, 1000.0 / 30) == 1u);   // 40 ms more one way at 33 ms frames
        CHECK(wotm_net::Holdback::latencyFrames(160, 20, 1000.0 / 60) == 2u);   // 70 ms at 16.7 ms is 4, capped at 2 (a round trip is the client's to inflate)
        CHECK(wotm_net::Holdback::latencyFrames(20, 20, 1000.0 / 60) == 0u);
        CHECK(wotm_net::Holdback::latencyFrames(10, 20, 1000.0 / 60) == 0u);
    }

    // a joiner still catching up plays no seat yet (its seat is the bot's): its reach is not the lead the members trail, its missing input
    // is not the match's frame, and it is judged by neither the Holdback nor the pace watch. Here its path runs 3 frames past the member's,
    // as a joiner's does when its delay is cut by the member's rollback window: counted, the member would trail it by 3
    TEST(judged_seats_leave_out_a_joiner_catching_up_from_the_lead)
    {
        using wotm_net::JudgedSeat;
        const std::vector<JudgedSeat> seats = {
            {false, true, false, false, 100, 101, 20, 20, 3, 0},    // Ana, the member
            {false, true, true, false, 103, 90, 300, 300, 9, 0},    // the joiner catching up: ahead of Ana, an input missing far back
        };
        const wotm_net::SeatJudging j = wotm_net::judgeSeats(seats, 1000.0 / 30);
        CHECK(j.frame == 101u);
        CHECK(j.holdback.size() == 2u && j.pace.size() == 2u);
        CHECK(j.holdback[0].active && j.holdback[0].behind == 0u && j.pace[0].behind == 0u);
        CHECK(!j.holdback[1].active && !j.pace[1].active && j.holdback[1].behind == 0u && j.pace[1].behind == 0u);
    }

    // nor does a joiner's round trip or delay change what the members' longer paths explain: a joiner nearer the server would otherwise
    // excuse a member's trail by the difference between its round trip and the joiner's, and one on a long delay by the difference
    // between the delays, so a member that holds the match back would go unnamed
    TEST(judged_seats_leave_out_a_joiner_catching_up_from_the_paths)
    {
        using wotm_net::JudgedSeat;
        const std::vector<JudgedSeat> seats = {
            {false, true, false, false, 100, 101, 160, 160, 4, 0},  // Ana, at the lead
            {false, true, false, false, 96, 97, 160, 160, 4, 0},    // Bia, 4 frames behind on the same path and delay
            {false, true, true, false, 60, 500, 0, 0, 10, 0},       // the joiner catching up: nearer the server, on a longer delay
        };
        const wotm_net::SeatJudging j = wotm_net::judgeSeats(seats, 1000.0 / 30);
        CHECK(j.frame == 97u);
        CHECK(j.holdback[1].behind == 4u && j.pace[1].behind == 4u);
        CHECK(j.holdback[0].behind == 0u && j.pace[0].behind == 0u);
        CHECK(!j.holdback[2].active && !j.pace[2].active);
    }

    // the path the members' trails are measured against: the longer one-way time and the shorter delay of each, against the nearest member
    // and the longest delay among the members (a gone seat and one with no connection count for neither)
    TEST(judged_seats_excuse_a_longer_path_and_a_shorter_delay)
    {
        using wotm_net::JudgedSeat;
        const std::vector<JudgedSeat> seats = {
            {false, true, false, false, 100, 101, 20, 20, 6, 0},    // Ana, near, at the lead, the longest delay
            {false, true, false, false, 94, 95, 220, 220, 3, 7},    // Bia, 100 ms further one way (3 frames), a delay 3 shorter
            {true, true, false, false, 200, 50, 0, 0, 15, 0},       // gone
            {false, false, false, false, 100, 101, 0, 0, 15, 0},    // no connection
        };
        const wotm_net::SeatJudging j = wotm_net::judgeSeats(seats, 1000.0 / 30);
        CHECK(j.frame == 95u);   // what the match waits on: Bia's next input (a gone seat's holds nothing back)
        CHECK(j.holdback[1].behind == 4u);   // 6 behind, less the path (3 frames, capped at 2)
        CHECK(j.pace[1].behind == 0u && j.pace[1].spreadMs == 7u);   // 6 behind, less 3 for the path and 3 for the shorter delay
        CHECK(!j.holdback[2].active && !j.holdback[3].active && j.holdback[0].active);
    }

    // away for 2 s, back, away for 2 s again: never over 3 s in one go, so nobody; and a member that left is never named
    TEST(holdback_counts_away_in_one_go_and_skips_members_who_left)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runHoldback(h, t, frame, 12, 60, {0, 0, 0}, {false, false, false}).slot < 0);
        CHECK(runHoldback(h, t, frame, 2, 60, {0, 0, 0}, {false, true, false}).slot < 0);
        CHECK(runHoldback(h, t, frame, 0.5, 60, {0, 0, 0}, {false, false, false}).slot < 0);
        CHECK(runHoldback(h, t, frame, 2, 60, {0, 0, 0}, {false, true, false}).slot < 0);
        wotm_net::Holdback g;
        uint32_t f2 = 0;
        wotm_net::Holdback::Decision d;
        for (double u = 0; u < 40 && d.slot < 0; u += 0.1)
            d = g.update(u, f2 += 1, 60, {{0, false, true}, {0, false, true}, {0, false, true}, {5, true, false}});
        CHECK(d.slot < 0);
    }

    // a page that never sends a real input can't keep the match from being judged: past kLoadMaxSec the grace starts anyway
    TEST(holdback_judges_a_match_that_never_moves_after_a_minute)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 3;
        const auto d = runHoldback(h, t, frame, 120, 0, {0, 0, 3}, {false, false, false});
        CHECK(d.slot == 2 && t > wotm_net::Holdback::kLoadMaxSec);
    }

    // the drop is for the severe case: a match at 80% of its rate (68LN ran at ~82% and felt much better) keeps everyone; under 75%
    // the one waited on goes
    TEST(holdback_threshold_is_75_percent)
    {
        CHECK(wotm_net::Holdback::kSlowShare == 0.75);
        wotm_net::Holdback a;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runHoldback(a, t, frame, 60, 24, {0, 0, 3}, {false, false, false}, 30).slot < 0);   // 24 of 30: 80%
        wotm_net::Holdback b;
        t = 0, frame = 0;
        CHECK(runHoldback(b, t, frame, 60, 21, {0, 0, 3}, {false, false, false}, 30).slot == 2);  // 21 of 30: 70%
    }

    // a slow pace with no member clearly behind the others (the network, or everyone a bit slow), or a pace at 80% and over: nobody
    TEST(holdback_drops_nobody_without_a_clear_bottleneck_or_a_slow_pace)
    {
        wotm_net::Holdback a;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runHoldback(a, t, frame, 40, 30, {1, 1, 1}, {false, false, false}).slot < 0);
        wotm_net::Holdback b;
        t = 0, frame = 0;
        CHECK(runHoldback(b, t, frame, 40, 50, {0, 0, 3}, {false, false, false}).slot < 0);   // 50 of 60 is over 80%
        wotm_net::Holdback c;
        t = 0, frame = 0;
        CHECK(runHoldback(c, t, frame, 40, 20, {0, 0, 3}, {false, false, false}, 30).slot == 2);   // a 30 Hz match: 20 of 30 is slow
    }

    // a member whose game is in the background for over 3 s while it holds everyone back (alone at the back) is named at once (one
    // hidden tab froze a 4-player match for 9 s); one whose game keeps up in the background is left alone
    TEST(holdback_names_a_member_away_for_over_3_s)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runHoldback(h, t, frame, 12, 60, {0, 0, 0}, {false, false, false}).slot < 0);
        CHECK(runHoldback(h, t, frame, 2.9, 0, {0, 2, 0}, {false, true, false}).slot < 0);
        const auto d = runHoldback(h, t, frame, 0.3, 0, {0, 2, 0}, {false, true, false});
        CHECK(d.slot == 1 && d.reason == wotm_net::Holdback::Reason::Away);
        wotm_net::Holdback g;
        t = 0, frame = 0;
        CHECK(runHoldback(g, t, frame, 12, 60, {0, 0, 0}, {false, false, false}).slot < 0);
        CHECK(runHoldback(g, t, frame, 10, 60, {0, 0, 0}, {false, true, false}).slot < 0);   // in the background, keeping up
    }

    // normal play at 30 Hz where member 1 trails by a frame in 4 samples of 10 (its farther path): never named on its own
    wotm_net::Holdback::Decision holdbackPlay(wotm_net::Holdback &h, double &t, uint32_t &frame, double secs, int phase = 0)
    {
        wotm_net::Holdback::Decision d;
        for (int i = 0; i < static_cast<int>(secs * 10 + 0.5) && d.slot < 0; ++i)
            d = runHoldback(h, t, frame, 0.1, 30, {0, (i + phase) % 10 < 4 ? 1u : 0u, 0}, {false, false, false}, 30);
        return d;
    }
    wotm_net::Holdback::Decision holdbackFreeze(wotm_net::Holdback &h, double &t, uint32_t &frame, double secs)
    {
        return runHoldback(h, t, frame, secs, 0, {0, 3, 0}, {false, false, false}, 30);
    }

    // One network outage (a player's connection held for 6 s, the desync matrix's stall) freezes everyone with that player alone at
    // the back, which over a 15 s window reads as 18 of 30 frames a second: it is not a slow device, so the window's longest freeze
    // (1 s to half the window) is left out of the pace and of who was at the back, once a minute
    TEST(holdback_keeps_a_player_through_one_outage)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        CHECK(holdbackPlay(h, t, frame, 20).slot < 0);
        CHECK(holdbackFreeze(h, t, frame, 6).slot < 0);   // the outage
        CHECK(holdbackPlay(h, t, frame, 60).slot < 0);    // and the match goes on
        CHECK(holdbackFreeze(h, t, frame, 7).slot < 0);   // another, a minute later
        CHECK(holdbackPlay(h, t, frame, 30).slot < 0);
    }

    // Still named: freezes that keep coming (3 s every 5 s, whatever the phase), a long one every 20 s (only one a minute is excused),
    // two close together, and one over half the window (a connection that is gone)
    TEST(holdback_names_freezes_that_keep_coming_and_long_ones)
    {
        for (int phase = 0; phase < 10; phase += 3)
        {
            wotm_net::Holdback h;
            double t = 0;
            uint32_t frame = 0;
            CHECK(holdbackPlay(h, t, frame, 20 + 0.1 * phase, phase).slot < 0);
            wotm_net::Holdback::Decision d;
            for (int i = 0; i < 10 && d.slot < 0; ++i)
                if ((d = holdbackFreeze(h, t, frame, 3)).slot < 0)
                    d = holdbackPlay(h, t, frame, 2, phase);
            CHECK(d.slot == 1 && d.reason == wotm_net::Holdback::Reason::Slow);
        }
        const auto named = [](std::initializer_list<std::pair<bool, double>> steps) {
            wotm_net::Holdback h;
            double t = 0;
            uint32_t frame = 0;
            wotm_net::Holdback::Decision d = holdbackPlay(h, t, frame, 20);
            for (const auto &s : steps)
                if (d.slot < 0)
                    d = s.first ? holdbackFreeze(h, t, frame, s.second) : holdbackPlay(h, t, frame, s.second);
            return d.slot == 1;
        };
        CHECK(named({{true, 7}, {false, 13}, {true, 7}, {false, 13}, {true, 7}, {false, 13}}));   // 7 s every 20 s
        CHECK(named({{true, 6}, {false, 3}, {true, 4}, {false, 15}}));                             // two in one window
        CHECK(named({{true, 9}, {false, 15}}));                                                    // over half the window
        CHECK(!named({{true, 7}, {false, 60}}));                                                   // just under: kept
    }
    // never down to one player: in a 2-player match nobody is named, whatever happens
    TEST(holdback_never_leaves_a_match_with_one_player)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runHoldback(h, t, frame, 60, 20, {0, 4}, {false, true}).slot < 0);
    }

    // a world fight of two people and bots is never judged; when a third person takes a seat, the pace from before (when nobody could be
    // named) does not count: the window starts then, and a member still holding the match back is named only after a full window of it.
    // The same each time the match becomes judgeable again (a member left, then another joined)
    TEST(holdback_judges_only_the_pace_since_the_match_became_judgeable)
    {
        wotm_net::Holdback h;
        double t = 0;
        uint32_t frame = 0;
        const std::vector<bool> two = {true, true, false}, three = {true, true, true};
        const std::vector<bool> none = {false, false, false};
        CHECK(runHoldback(h, t, frame, 40, 4, {0, 3, 0}, none, 30, two).slot < 0);           // 2 people at 4 of 30 frames a second: never judged
        CHECK(runHoldback(h, t, frame, 14.5, 4, {0, 3, 0}, none, 30, three).slot < 0);       // a third takes a seat: a fresh window
        const auto d = runHoldback(h, t, frame, 1, 4, {0, 3, 0}, none, 30, three);
        CHECK(d.slot == 1 && d.reason == wotm_net::Holdback::Reason::Slow);
        // judgeable again later: member 1 left (2 people), then someone took seat 1 again
        wotm_net::Holdback g;
        t = 0, frame = 0;
        const std::vector<bool> left = {true, false, true};
        CHECK(runHoldback(g, t, frame, 20, 30, {0, 0, 0}, none, 30, three).slot < 0);
        CHECK(runHoldback(g, t, frame, 30, 4, {0, 0, 3}, none, 30, left).slot < 0);
        CHECK(runHoldback(g, t, frame, 14.5, 4, {0, 0, 3}, none, 30, three).slot < 0);
        CHECK(runHoldback(g, t, frame, 1, 4, {0, 0, 3}, none, 30, three).slot == 2);
    }

    // ---- showing who holds the match back (wotm_net_pacewatch.hpp) ----

    // feeds `secs` of 100 ms samples (the match frame advances `fps` a second; `behind[i]`, `spread[i]` ms and `capped[i]` (1: its round
    // trip is past what the input delay can cover) per member) and returns the note after the last one
    wotm_net::PaceWatch::Note runPaceWatch(wotm_net::PaceWatch &w, double &t, uint32_t &frame, double secs, double fps,
                                           const std::vector<uint32_t> &behind, const std::vector<uint32_t> &spread = {},
                                           const std::vector<uint32_t> &capped = {}, int hz = 30)
    {
        double carry = 0;
        wotm_net::PaceWatch::Note n;
        for (double end = t + secs; t < end - 1e-9; t += 0.1)
        {
            carry += fps * 0.1;
            frame += static_cast<uint32_t>(carry);
            carry -= static_cast<uint32_t>(carry);
            std::vector<wotm_net::PaceWatch::Member> ms;
            for (size_t i = 0; i < behind.size(); ++i)
                ms.push_back({behind[i], false, true, i < spread.size() ? spread[i] : 0u, i < capped.size() && capped[i] != 0});
            n = w.update(t, frame, hz, ms);
        }
        return n;
    }

    using PW = wotm_net::PaceWatch;

    // a member alone at the back while the match runs at two thirds of its rate, for over 5 s after the first 10 s: its device is slow
    TEST(pacewatch_names_a_slow_device)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runPaceWatch(w, t, frame, 10, 30, {0, 0, 0}).slot < 0);              // the first 10 s don't count
        CHECK(runPaceWatch(w, t, frame, 4, 20, {0, 0, 1}).slot < 0);               // 4 s of slow pace: not sustained yet
        const auto n = runPaceWatch(w, t, frame, 3, 20, {0, 0, 1});
        CHECK(n.slot == 2 && n.cause == PW::Cause::Device);
    }

    // the same trail, with round trips that spread widely or a path past what the input delay covers: it is the connection
    TEST(pacewatch_calls_an_unsteady_or_over_long_path_the_connection)
    {
        {
            PW w;
            double t = 0;
            uint32_t frame = 0;
            runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
            const auto n = runPaceWatch(w, t, frame, 8, 20, {0, 0, 1}, {0, 0, 120});
            CHECK(n.slot == 2 && n.cause == PW::Cause::Connection);
        }
        {
            PW w;
            double t = 0;
            uint32_t frame = 0;
            runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
            const auto n = runPaceWatch(w, t, frame, 8, 20, {0, 1, 0}, {}, {0, 1, 0});
            CHECK(n.slot == 1 && n.cause == PW::Cause::Connection);
        }
    }

    // a match that keeps its rate shows nobody, even when someone trails by a frame all the time
    TEST(pacewatch_shows_nobody_in_a_fair_match)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        CHECK(runPaceWatch(w, t, frame, 60, 30, {0, 1, 0}).slot < 0);
        CHECK(runPaceWatch(w, t, frame, 30, 29, {0, 1, 0}, {0, 150, 0}).slot < 0);
    }

    // a freeze of about a second is an outage, not slowness: it is not shown
    TEST(pacewatch_ignores_a_one_second_freeze)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 20, 30, {0, 0, 0});
        PW::Note n = runPaceWatch(w, t, frame, 1, 0, {0, 0, 3});
        CHECK(n.slot < 0);
        for (int i = 0; i < 100; ++i)
        {
            n = runPaceWatch(w, t, frame, 0.1, 30, {0, 0, 0});
            CHECK(n.slot < 0);
        }
    }

    // someone who trails by a frame in healthy play is not blamed for another member's short freeze: only samples taken while the match
    // runs slow count towards who is at the back
    TEST(pacewatch_blames_nobody_for_a_short_freeze_of_someone_else)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 30, 30, {0, 1, 0});
        PW::Note n = runPaceWatch(w, t, frame, 1.4, 0, {3, 1, 0});
        CHECK(n.slot < 0);
        for (int i = 0; i < 100; ++i)
        {
            n = runPaceWatch(w, t, frame, 0.1, 30, {0, 1, 0});
            CHECK(n.slot < 0);
        }
    }

    // two members take turns at the back: nobody is alone at the back for most of the window, so nobody is shown; two that trail
    // alike are not told apart either
    TEST(pacewatch_shows_nobody_when_two_members_take_turns_or_tie)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
        for (int i = 0; i < 100; ++i)
            CHECK(runPaceWatch(w, t, frame, 0.5, 20, i % 2 ? std::vector<uint32_t>{0, 1, 0} : std::vector<uint32_t>{0, 0, 1}).slot < 0);
        PW tied;
        t = 0, frame = 0;
        runPaceWatch(tied, t, frame, 10, 30, {0, 0, 0});
        CHECK(runPaceWatch(tied, t, frame, 20, 20, {0, 1, 1}).slot < 0);
    }

    // the note goes once the match is back at its rate, within a couple of seconds
    TEST(pacewatch_clears_when_the_match_recovers)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
        CHECK(runPaceWatch(w, t, frame, 10, 20, {0, 0, 1}).slot == 2);
        CHECK(runPaceWatch(w, t, frame, 1, 30, {0, 0, 0}).slot == 2);   // one good second is not enough
        CHECK(runPaceWatch(w, t, frame, 2, 30, {0, 0, 0}).slot < 0);
    }

    // it also goes when the match stays slow but the member is no longer the one at the back for most of the window
    TEST(pacewatch_clears_when_the_member_is_no_longer_at_the_back)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
        CHECK(runPaceWatch(w, t, frame, 10, 20, {0, 0, 1}).slot == 2);
        CHECK(runPaceWatch(w, t, frame, 2, 20, {0, 0, 0}).slot == 2);
        CHECK(runPaceWatch(w, t, frame, 2, 20, {0, 0, 0}).slot < 0);
    }

    // nobody is shown in the first seconds (a page still loading the stage holds every frame back), nor while the match has not moved;
    // a match that never moves is judged after a minute and the grace
    TEST(pacewatch_waits_for_the_match_to_move)
    {
        {
            PW w;
            double t = 0;
            uint32_t frame = 0;
            CHECK(runPaceWatch(w, t, frame, 30, 0, {0, 0, 2}).slot < 0);   // 30 s without a frame
            CHECK(runPaceWatch(w, t, frame, 9, 15, {0, 0, 2}).slot < 0);   // the grace counts from the first frame
        }
        {
            PW w;
            double t = 0;
            uint32_t frame = 0;
            CHECK(runPaceWatch(w, t, frame, 70, 0, {0, 0, 2}).slot < 0);   // 60 s of nothing, then the 10 s grace
            const auto n = runPaceWatch(w, t, frame, 7, 0, {0, 0, 2});
            CHECK(n.slot == 2);
        }
    }

    // a member in the background is the holdback's business: it never takes the blame from the active member who trails by a frame, even
    // when it trails by more
    TEST(pacewatch_does_not_blame_an_active_member_for_one_in_the_background)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
        PW::Note n;
        for (int i = 0; i < 100; ++i)
        {
            frame += 2;
            n = w.update(t += 0.1, frame, 30, {{0, false, true}, {1, false, true}, {5, true, true}});
        }
        CHECK(n.slot < 0);
    }

    // a shown member who leaves, is dropped or goes to the background is not named on the next sample
    TEST(pacewatch_stops_naming_a_member_who_left_or_went_away)
    {
        for (int how = 0; how < 2; ++how)
        {
            PW w;
            double t = 0;
            uint32_t frame = 0;
            runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
            CHECK(runPaceWatch(w, t, frame, 8, 20, {0, 0, 1}).slot == 2);
            frame += 2;
            const PW::Member gone = how == 0 ? PW::Member{1, false, false} : PW::Member{1, true, true};
            CHECK(w.update(t += 0.1, frame, 30, {{0, false, true}, {0, false, true}, gone}).slot < 0);
        }
    }

    // with two members left it still shows: nothing is dropped here, so the usual floor of two players does not apply
    TEST(pacewatch_shows_in_a_two_player_match)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 10, 30, {0, 0});
        const auto n = runPaceWatch(w, t, frame, 8, 20, {0, 1});
        CHECK(n.slot == 1 && n.cause == PW::Cause::Device);
    }

    // a slow device's round trips wobble now and then (its pongs wait for its busy thread): a few seconds of that do not turn the note
    // into "connection", and a connection that stays bad for the whole window does
    TEST(pacewatch_keeps_its_cause_through_a_short_wobble)
    {
        PW w;
        double t = 0;
        uint32_t frame = 0;
        runPaceWatch(w, t, frame, 10, 30, {0, 0, 0});
        auto n = runPaceWatch(w, t, frame, 8, 20, {0, 0, 1}, {0, 0, 5});
        CHECK(n.slot == 2 && n.cause == PW::Cause::Device);
        for (int i = 0; i < 20; ++i)   // 2 s of a wobbling round trip
        {
            n = runPaceWatch(w, t, frame, 0.1, 20, {0, 0, 1}, {0, 0, 80});
            CHECK(n.slot == 2 && n.cause == PW::Cause::Device);
        }
        for (int i = 0; i < 60; ++i)
            n = runPaceWatch(w, t, frame, 0.1, 20, {0, 0, 1}, {0, 0, 80});
        CHECK(n.slot == 2 && n.cause == PW::Cause::Connection);
        for (int i = 0; i < 20; ++i)   // and back: a short calm is not enough, a whole window is
        {
            n = runPaceWatch(w, t, frame, 0.1, 20, {0, 0, 1}, {0, 0, 5});
            CHECK(n.slot == 2 && n.cause == PW::Cause::Connection);
        }
        for (int i = 0; i < 40; ++i)
            n = runPaceWatch(w, t, frame, 0.1, 20, {0, 0, 1}, {0, 0, 5});
        CHECK(n.slot == 2 && n.cause == PW::Cause::Device);
    }

    // the trail that counts is what a member's inputs trail beyond what its steady path and its shorter input delay account for: a healthy
    // far player is not the one at the back, one that trails by more than that still is
    TEST(pacewatch_compensates_a_trail_for_the_path_and_the_delay)
    {
        const double frameMs = 1000.0 / 60;
        CHECK(PW::compensate(1, 20, 20, 7, 7, frameMs) == 1u);     // the best path, the longest delay: as it is
        CHECK(PW::compensate(3, 120, 20, 5, 5, frameMs) == 0u);    // 100 ms more round trip: 3 frames of one-way time
        CHECK(PW::compensate(8, 120, 20, 5, 5, frameMs) == 5u);    // and it still trails beyond that
        CHECK(PW::compensate(3, 20, 20, 4, 7, frameMs) == 0u);     // a delay 3 frames shorter than the longest
        CHECK(PW::compensate(2, 10, 20, 7, 7, frameMs) == 2u);     // no negative path
        CHECK(PW::compensate(2, 100, 20, 7, 7, 0.0) == 2u);        // no frame length: nothing to take off
    }

    // how far the worst round trips rise above the base one (RttWindow::spreadMs): a spike that lasts for seconds counts, a steady
    // high round trip does not
    TEST(rtt_window_spread_is_the_worst_above_the_usual)
    {
        wotm_net::proto::RttWindow steady, spiking, high, mostlySpiking;
        for (int i = 0; i < 16; ++i)
        {
            steady.add(20);
            high.add(160);
            spiking.add(i % 16 < 5 ? 140 : 20);   // 5 of the last 16 samples are high: a spike of 2.5 s in 8 s
            mostlySpiking.add(i % 16 < 11 ? 140 : 20);   // 11 of 16: a duty cycle of 69%, and the base level is still the low one
        }
        CHECK(steady.spreadMs() == 0u);
        CHECK(high.spreadMs() == 0u);
        CHECK(spiking.spreadMs() == 120u);
        CHECK(wotm_net::proto::RttWindow().spreadMs() == 0u);
        // the base level is a low one (the fourth lowest of 16): spikes in up to three quarters of the window leave it, a steady level is it
        CHECK(steady.baseMs() == 20u && high.baseMs() == 160u && spiking.baseMs() == 20u && mostlySpiking.baseMs() == 20u &&
              wotm_net::proto::RttWindow().baseMs() == 0u);
        CHECK(mostlySpiking.spreadMs() == 120u);
    }

    // a window with no samples has no base round trip at all: that is not the same as a path that really costs 0 ms (loopback, a LAN),
    // whose spikes must still count
    TEST(rtt_window_empty_is_not_a_zero_base)
    {
        wotm_net::proto::RttWindow w;
        CHECK(w.empty());
        for (int i = 0; i < 16; ++i)
            w.add(0);
        CHECK(!w.empty() && w.baseMs() == 0u);
        for (int i = 0; i < 4; ++i)
            w.add(150);   // a spike of 2 s on a 0 ms path: the base stays 0 and the spread shows it
        CHECK(w.baseMs() == 0u && w.spreadMs() == 150u);
    }

    // The input delay is capped at 15 frames. A path past that cap is a connection problem of the member whose round trip makes it, not of
    // a near member whose device is slow: only the member with the longest round trip is over the cap
    TEST(proto_over_delay_cap_names_only_the_member_whose_round_trip_makes_it)
    {
        namespace pr = wotm_net::proto;
        const double frameMs = 1000.0 / 60;
        CHECK(pr::overDelayCap({520, 20}, 0, frameMs));        // 16.4 frames of path: the far member
        CHECK(!pr::overDelayCap({520, 20}, 1, frameMs));       // the near member shares the path but not the blame
        CHECK(!pr::overDelayCap({20, 20}, 0, frameMs) && !pr::overDelayCap({20, 20}, 1, frameMs));
        CHECK(!pr::overDelayCap({250, 20}, 0, frameMs));       // 8.2 frames: the delay covers it
        CHECK(pr::overDelayCap({300, 300}, 0, frameMs) && pr::overDelayCap({300, 300}, 1, frameMs));   // both make it
        const std::vector<uint32_t> three = {520, 300, 20};    // in 3 or more players the far member alone is over the cap
        CHECK(pr::overDelayCap(three, 0, frameMs) && !pr::overDelayCap(three, 1, frameMs) && !pr::overDelayCap(three, 2, frameMs));
        CHECK(!pr::overDelayCap({900}, 0, frameMs));           // nobody else to reach
        CHECK(!pr::overDelayCap({0, 0, 0}, 7, frameMs));       // not a member
    }

    // the trail that counts uses the delay the round trips call for (s.path), not the advised one: a rollback cut lowers the advised delay
    // by the budget and reach() already adds that back, so subtracting the advised gap too would take the cut off twice
    TEST(pacewatch_compensates_with_the_delay_the_path_calls_for)
    {
        const double frameMs = 1000.0 / 60;
        // two members whose paths call for the same 7 frames, one of them cut by 3 for rollback (advised 4): no delay gap between them
        CHECK(PW::compensate(2, 20, 20, 7, 7, frameMs) == 2u);
        CHECK(PW::compensate(2, 20, 20, 4, 7, frameMs) == 0u);   // the advised delay would have excused it, wrongly
    }

    // A config hash is "<settings hash>:<mods digest>": a refusal says which part differs, so a player knows whether to import the
    // host's creations or to check the match settings
    TEST(config_mismatch_names_the_part_that_differs)
    {
        namespace ch = wotm_net::confighash;
        CHECK(ch::compose("1111", "aaaa") == "1111:aaaa");
        CHECK(ch::mismatch("1111:aaaa", "1111:bbbb") == "the mods (creations) differ");
        CHECK(ch::mismatch("1111:aaaa", "2222:aaaa") == "the game settings differ");
        CHECK(ch::mismatch("1111:aaaa", "2222:bbbb") == "the game settings and the mods (creations) differ");
        CHECK(ch::mismatch("cfgA", "cfgB").empty());   // a hash without the two parts (an older client): nothing more to say
        CHECK(ch::mismatch("1111:aaaa", "cfgB").empty());
    }

    TEST(timeline_first_frames_are_neutral_for_the_delay)
    {
        InputTimeline t(2, 3);
        CHECK(t.ready(0) && t.ready(1) && t.ready(2));
        CHECK(!t.ready(3));
        CHECK(t.get(0, 2) == PadState{});
        CHECK(t.nextMissing(0) == 3 && t.nextMissing(1) == 3);
    }

    TEST(timeline_frame_is_ready_only_with_every_player)
    {
        InputTimeline t(3, 2);
        t.set(0, 2, pressed(0x4000));
        t.set(2, 2, pressed(0x0010));
        CHECK(!t.ready(2));
        t.set(1, 2, PadState{});
        CHECK(t.ready(2));
        CHECK(t.get(0, 2) == pressed(0x4000));
        CHECK(t.get(2, 2) == pressed(0x0010));
    }

    TEST(timeline_next_missing_is_the_first_gap)
    {
        InputTimeline t(1, 1);
        t.set(0, 1, PadState{});
        t.set(0, 3, PadState{});
        CHECK(t.nextMissing(0) == 2);
        t.set(0, 2, PadState{});
        CHECK(t.nextMissing(0) == 4);
    }

    TEST(timeline_keeps_the_first_value_of_a_frame)
    {
        InputTimeline t(1, 0);
        t.set(0, 0, pressed(0x4000));
        t.set(0, 0, pressed(0x8000));   // a repeat (redundant packet) never replaces what already arrived
        CHECK(t.get(0, 0) == pressed(0x4000));
    }

    // a seat under the game's AI (a world's bot) carries the bot mark in its input; a player's own camera settings never set it
    TEST(bot_input_is_marked_and_a_players_input_is_not)
    {
        CHECK(PadState::botInput().bot());
        CHECK(!PadState{}.bot());
        PadState s = pressed(0x10);
        s.cam = wotm::camsettings::pack({true, true, true, 10});
        CHECK(!s.bot());
        CHECK(PadState::botInput().buttons == PadState{}.buttons && PadState::botInput().lx == 0x80u);
    }

    // the neutral frames before the first delay are bot inputs for the seats the AI holds from the start
    TEST(timeline_bot_seats_start_with_bot_inputs)
    {
        InputTimeline t(3, 2, {false, true, false});
        CHECK(t.get(1, 0).bot() && t.get(1, 1).bot());
        CHECK(!t.get(0, 0).bot() && !t.get(2, 1).bot());
        CHECK(t.ready(1) && !t.ready(2));
    }

    // a late joiner's timeline starts at the snapshot's frame: everything before it counts as present (the snapshot holds its effect),
    // inputs that arrived ahead of it count from there on
    TEST(timeline_started_late_counts_earlier_frames_as_present)
    {
        InputTimeline t(2, 2);
        t.set(0, 100, pressed(1));
        t.set(1, 100, pressed(2));
        t.set(1, 101, pressed(3));
        CHECK(!t.ready(50) && t.nextMissing(0) == 2u);
        t.startAt(100);
        CHECK(t.ready(99) && t.ready(100) && !t.ready(101));
        CHECK(t.nextMissing(0) == 101u && t.nextMissing(1) == 102u && t.firstMissing() == 101u);
        CHECK(t.get(1, 101) == pressed(3));
        t.set(0, 40, pressed(9));   // before the start: ignored
        CHECK(t.get(0, 40) == PadState{});
    }

    TEST(timeline_discard_drops_old_frames_but_keeps_progress)
    {
        InputTimeline t(1, 0);
        for (uint32_t f = 0; f < 10; ++f)
            t.set(0, f, pressed(static_cast<uint16_t>(f)));
        t.discardBefore(8);
        CHECK(t.nextMissing(0) == 10);
        CHECK(t.ready(9) && t.get(0, 9) == pressed(9));
        t.set(0, 3, pressed(0x1234));   // frame already discarded: ignored
        CHECK(t.nextMissing(0) == 10);
    }

    TEST(timeline_dropped_player_is_neutral_from_the_drop_frame)
    {
        InputTimeline t(2, 1);
        t.set(0, 1, pressed(1));
        t.set(1, 1, pressed(2));
        t.drop(1, 2);
        t.set(0, 2, pressed(3));
        CHECK(t.ready(2) && t.ready(500) == false);
        CHECK(t.get(1, 2) == PadState{});
        CHECK(t.get(1, 1) == pressed(2));
        t.set(1, 5, pressed(7));   // late input after the drop: ignored
        CHECK(t.get(1, 5) == PadState{});
    }

    // the first frame some player's input is missing for: every frame before it is complete. A dropped player never holds it back
    TEST(timeline_first_missing_is_the_earliest_gap_of_any_player)
    {
        InputTimeline t(3, 1);
        CHECK(t.firstMissing() == 1u);
        t.set(0, 1, pressed(1));
        t.set(0, 2, pressed(1));
        t.set(1, 1, pressed(2));
        CHECK(t.firstMissing() == 1u);   // player 3 has nothing for frame 1
        t.set(2, 1, pressed(3));
        CHECK(t.firstMissing() == 2u);
        t.drop(1, 2);
        CHECK(t.firstMissing() == 2u);   // player 3 still lacks frame 2
        t.set(2, 2, pressed(3));
        t.set(2, 3, pressed(3));
        CHECK(t.firstMissing() == 3u);   // player 1 lacks frame 3; the dropped player 2 counts as complete
    }

    TEST(local_delay_schedules_sampled_input_ahead)
    {
        InputTimeline t(2, 3);
        CHECK(t.scheduleLocal(1, 0, pressed(0x4000)) == 3u);   // the sample from frame 0 applies at frame 0 + delay
        CHECK(t.has(1, 3) && t.get(1, 3) == pressed(0x4000));
        CHECK(!t.has(0, 3));
    }

    // ---- local delay schedule: the delay moves one frame at a time and every frame still gets exactly one input ----
    using wotm_net::LocalSchedule;
    using Fills = std::vector<std::pair<uint32_t, PadState>>;

    PadState moved(uint16_t mask, int16_t mx)
    {
        PadState s = pressed(mask);
        s.mouseX = mx;
        return s;
    }

    TEST(schedule_puts_each_sample_delay_frames_ahead)
    {
        LocalSchedule s(3);
        CHECK(s.delay() == 3u);
        CHECK(s.push(pressed(1)) == Fills({{3u, pressed(1)}}));
        CHECK(s.push(pressed(2)) == Fills({{4u, pressed(2)}}));
    }

    TEST(schedule_grows_on_a_steady_sample_by_repeating_the_last_frame_without_its_mouse)
    {
        LocalSchedule s(3);
        s.push(moved(1, 5));
        s.setTarget(4);
        CHECK(s.push(moved(2, 0)) == Fills({{4u, moved(2, 0)}}));   // input changed: no step yet
        CHECK(s.delay() == 3u);
        CHECK(s.push(moved(2, 7)) == Fills({{5u, moved(2, 0)}, {6u, moved(2, 7)}}));   // the same buttons: steps
        CHECK(s.delay() == 4u);
        CHECK(s.push(moved(2, 0)) == Fills({{7u, moved(2, 0)}}));
    }

    TEST(schedule_shrinks_on_a_steady_sample_by_skipping_it_and_keeps_its_mouse)
    {
        LocalSchedule s(4);
        s.push(pressed(1));
        s.setTarget(3);
        CHECK(s.push(moved(1, 9)).empty());   // the same buttons as frame 4: skipped, frame 5 comes from the next sample
        CHECK(s.delay() == 3u);
        CHECK(s.push(moved(1, 1)) == Fills({{5u, moved(1, 10)}}));   // the skipped sample's mouse motion is not lost
        CHECK(s.push(pressed(1)) == Fills({{6u, pressed(1)}}));
    }

    // a held stick wobbles a little every frame: only the buttons decide (a repeated or skipped stick sample only shifts it by a frame)
    TEST(schedule_steps_while_a_stick_wobbles)
    {
        LocalSchedule s(4);
        s.setTarget(3);
        PadState held = pressed(1);
        for (uint8_t i = 0; i < 4 && s.delay() == 4u; ++i)
        {
            held.lx = static_cast<uint8_t>(0x20 + i);
            s.push(held);
        }
        CHECK(s.delay() == 3u);
    }

    // a target that came back to the delay forgets the wait, so the next rise waits its full kForceGrowAfter again
    TEST(schedule_restarts_the_wait_when_the_target_changes)
    {
        LocalSchedule s(3);
        s.setTarget(4);
        for (uint32_t i = 0; i < 25; ++i)
            s.push(pressed(static_cast<uint16_t>(i + 1)));
        s.setTarget(3);
        s.setTarget(4);
        uint32_t n = 0;
        while (s.delay() == 3u && n < 1000u)
            s.push(pressed(static_cast<uint16_t>(100 + n++)));
        CHECK(n == LocalSchedule::kForceGrowAfter + 1u);
    }

    TEST(schedule_never_shrinks_while_the_input_changes)
    {
        LocalSchedule s(4);
        s.setTarget(2);
        for (uint32_t i = 0; i < 200; ++i)
            CHECK(s.push(pressed(static_cast<uint16_t>(i + 1))).size() == 1u);
        CHECK(s.delay() == 4u);
    }

    TEST(schedule_grows_anyway_after_waiting_long_enough)
    {
        LocalSchedule s(3);
        s.setTarget(4);
        uint32_t i = 0;
        while (s.delay() == 3u && i < 1000u)
        {
            s.push(pressed(static_cast<uint16_t>(i + 1)));
            ++i;
        }
        CHECK(s.delay() == 4u && i == LocalSchedule::kForceGrowAfter + 1u);
    }

    TEST(schedule_steps_one_frame_at_a_time_with_a_gap)
    {
        LocalSchedule s(2);
        s.setTarget(5);
        std::vector<uint32_t> stepAt;
        for (uint32_t i = 0; i < 100; ++i)
        {
            const uint32_t before = s.delay();
            s.push(PadState{});
            CHECK(s.delay() <= before + 1u);
            if (s.delay() != before)
                stepAt.push_back(i);
        }
        CHECK(s.delay() == 5u && stepAt.size() == 3u);
        for (size_t k = 1; k < stepAt.size(); ++k)
            CHECK(stepAt[k] - stepAt[k - 1] >= LocalSchedule::kStepGap);
    }

    // random inputs and targets: the frames filled are exactly delay, delay + 1, ... with no gap and no repeat
    TEST(schedule_fills_every_frame_once_whatever_the_targets)
    {
        LocalSchedule s(3);
        uint32_t next = 3, seed = 7;
        bool contiguous = true;
        for (uint32_t i = 0; i < 5000; ++i)
        {
            seed = seed * 1103515245u + 12345u;
            if ((seed >> 16) % 97u == 0u)
                s.setTarget(1u + (seed >> 8) % 15u);
            const PadState in = pressed(static_cast<uint16_t>((seed >> 20) % 4u));
            for (const auto &f : s.push(in))
                contiguous = contiguous && f.first == next++;
            contiguous = contiguous && next == i + 1u + s.delay();
        }
        CHECK(contiguous);
    }

    // ---- rollback: predictions and the window (wotm_prediction.hpp) ----
    using wotm_net::PredictedInputs;

    // the inputs that have arrived, for PredictedInputs::firstWrong
    struct Arrived
    {
        std::map<std::pair<int, uint32_t>, PadState> in;
        bool operator()(int player, uint32_t frame, PadState &s) const
        {
            const auto it = in.find({player, frame});
            if (it == in.end())
                return false;
            s = it->second;
            return true;
        }
    };

    // a prediction that turns out right is dropped; one whose input hasn't arrived stays outstanding
    TEST(predictions_right_ones_are_dropped)
    {
        PredictedInputs p;
        Arrived a;
        for (uint32_t f = 1; f < 4; ++f)
            p.predicted(f, 1, pressed(2));
        CHECK(p.oldest() == 1u);
        a.in[{1, 1}] = pressed(2);
        a.in[{1, 2}] = pressed(2);
        CHECK(p.firstWrong(a) == PredictedInputs::kNone);
        CHECK(p.oldest() == 3u);
        a.in[{1, 3}] = pressed(2);
        CHECK(p.firstWrong(a) == PredictedInputs::kNone);
        CHECK(p.oldest() == PredictedInputs::kNone);
    }

    // the first wrong prediction is where the rollback starts, whichever player it was; it and every prediction after it are dropped
    // (the redo records them again), the right ones before it too
    TEST(predictions_first_wrong_one_names_the_frame)
    {
        PredictedInputs p;
        Arrived a;
        for (uint32_t f = 11; f < 15; ++f)
            for (int q = 1; q < 3; ++q)
                p.predicted(f, q, pressed(4));
        a.in[{1, 11}] = pressed(4);   // right
        a.in[{2, 11}] = pressed(4);   // right
        a.in[{2, 12}] = pressed(4);   // right
        a.in[{1, 12}] = pressed(5);   // wrong: frame 12
        a.in[{2, 13}] = pressed(6);   // wrong too, later
        CHECK(p.firstWrong(a) == 12u);
        CHECK(p.oldest() == PredictedInputs::kNone);
    }

    // each (frame, player) is recorded once: the game reads the pad twice per frame and the first read is what the frame used
    TEST(predictions_keep_the_first_record_of_a_frame)
    {
        PredictedInputs p;
        Arrived a;
        p.predicted(5, 0, pressed(1));
        p.predicted(5, 0, pressed(2));
        a.in[{0, 5}] = pressed(1);
        CHECK(p.firstWrong(a) == PredictedInputs::kNone && p.oldest() == PredictedInputs::kNone);
    }

    // every read of a frame uses what its first read predicted: an earlier input arriving between two reads must not change the frame's
    // input (the check compares only the recorded one)
    TEST(predictions_are_latched_per_frame_and_player)
    {
        PredictedInputs p;
        PadState s;
        CHECK(!p.used(5, 1, s));
        p.predicted(5, 1, pressed(1));
        CHECK(p.used(5, 1, s) && s == pressed(1));
        CHECK(!p.used(5, 0, s) && !p.used(6, 1, s));
    }

    // check() names the first wrong frame and whether a wrong prediction differs in its buttons (a press or a release), and keeps the
    // wrong ones (a correction of the sticks and the mouse may wait): the frame stays unconfirmed until dropFrom, at the rollback
    TEST(predictions_check_tells_buttons_from_sticks_and_keeps_the_wrong_ones)
    {
        PredictedInputs p;
        Arrived a;
        PadState stick = pressed(4);
        for (uint32_t f = 11; f < 15; ++f)
            p.predicted(f, 1, pressed(4));
        a.in[{1, 11}] = pressed(4);   // right: dropped
        stick.lx = 200;
        a.in[{1, 12}] = stick;        // wrong in the stick only
        PredictedInputs::Wrong w = p.check(a);
        CHECK(w.frame == 12u && !w.buttons);
        CHECK(p.oldest() == 12u);     // kept: frame 12 is not confirmed until it is redone
        a.in[{1, 13}] = pressed(5);   // a wrong button later
        w = p.check(a);
        CHECK(w.frame == 12u && w.buttons);
        p.dropFrom(w.frame);          // the rollback redoes 12 on: their predictions are recorded anew
        CHECK(p.oldest() == PredictedInputs::kNone);
        CHECK(p.check(a).frame == PredictedInputs::kNone);
    }

    // a wrong prediction is corrected at the next boundary when it differs in a button, at a lockstep point (a dialog) or with no wait
    // (defer 1); one wrong only in the sticks, the mouse or the camera settings waits until `defer` frames have run since it was seen
    TEST(predictions_a_wrong_stick_waits_its_frames_and_a_wrong_button_does_not)
    {
        using W = PredictedInputs::Wrong;
        const uint32_t none = PredictedInputs::kNone;
        CHECK(!wotm_net::correctNow(W{10, false}, 12, none, 3, false));   // seen now: waits
        CHECK(!wotm_net::correctNow(W{10, false}, 13, 12, 3, false));
        CHECK(wotm_net::correctNow(W{10, false}, 14, 12, 3, false));      // 3 frames since: now
        CHECK(wotm_net::correctNow(W{10, true}, 12, none, 3, false));     // a button: at once
        CHECK(wotm_net::correctNow(W{10, false}, 12, none, 1, false));    // no wait asked
        CHECK(wotm_net::correctNow(W{10, false}, 12, none, 3, true));     // a lockstep point
    }

    // the frames a rollback goes back over are recorded anew: clear() forgets everything (a barrier: stage load)
    TEST(predictions_clear_forgets_them)
    {
        PredictedInputs p;
        p.predicted(3, 1, pressed(1));
        p.clear();
        CHECK(p.oldest() == PredictedInputs::kNone);
        Arrived a;
        a.in[{1, 3}] = pressed(9);
        CHECK(p.firstWrong(a) == PredictedInputs::kNone);
    }

    // The window a PC can afford: the most frames w with played + save + restore + w redone frames under 90% of the frame (every frame
    // may roll back while a remote player moves a stick), capped by the setting
    TEST(window_affordable_fits_the_redo_in_the_frame)
    {
        using wotm_net::FrameCosts;
        const double f60 = 1000.0 / 60.0, f30 = 1000.0 / 30.0;
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 5.5}, f60, 3) == 1u);    // Chrome, fast Mac: 14.1 of 15.0
        CHECK(wotm_net::affordableWindow(FrameCosts{11.1, 3.1, 3.0, 10.7}, f60, 3) == 0u);  // Firefox: 17.2 already
        CHECK(wotm_net::affordableWindow(FrameCosts{3.0, 1.4, 1.0, 2.5}, f60, 3) == 3u);    // native: 3.8 would fit
        CHECK(wotm_net::affordableWindow(FrameCosts{3.0, 1.4, 1.0, 2.5}, f60, 2) == 2u);
        CHECK(wotm_net::affordableWindow(FrameCosts{15.2, 2.1, 2.0, 14.8}, f30, 3) == 0u);  // Chrome, 8 monsters at 30 Hz: 34.1 of 30.0
        CHECK(wotm_net::affordableWindow(FrameCosts{10.6, 2.9, 2.2, 9.7}, f30, 3) == 1u);   // native, 8 monsters: 25.4 of 30.0
        CHECK(wotm_net::affordableWindow(FrameCosts{3.0, 1.0, 1.0, 0.0}, f60, 2) == 2u);    // a redo measured at 0: the cap
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 5.5}, f60, 0) == 0u);    // rollback off
    }

    // Rollback's cap: WOTM_ROLLBACK asks for one (0: off; past the most: the most, kMaxClockWindow on the server clock, kMaxWindow in
    // lockstep); unset, a seated member of a fight on the server clock gets kMaxClockWindow, which its measured costs bring down
    // (affordableWindow), and everyone else none: a lockstep fight, a spectator or the server's copy (they predict nothing), a thin
    // player (it runs no game)
    TEST(rollback_is_on_by_default_for_a_member_on_the_server_clock)
    {
        CHECK(wotm_net::rollbackCap(nullptr, true, true) == wotm_net::proto::kMaxClockWindow);
        CHECK(wotm_net::rollbackCap("", true, true) == wotm_net::proto::kMaxClockWindow);   // set to nothing: as unset
        CHECK(wotm_net::rollbackCap(nullptr, false, true) == 0u);                            // lockstep
        CHECK(wotm_net::rollbackCap(nullptr, true, false) == 0u);                            // a watcher, the copy or a thin player
        CHECK(wotm_net::rollbackCap("0", true, true) == 0u);                                 // turned off (a phone, by its page)
        CHECK(wotm_net::rollbackCap("2", false, true) == 2u);                                // asked for in lockstep
        CHECK(wotm_net::rollbackCap("2", true, true) == 2u);
        CHECK(wotm_net::rollbackCap("9", true, true) == wotm_net::proto::kMaxClockWindow);
        CHECK(wotm_net::rollbackCap("6", false, true) == wotm_net::proto::kMaxWindow);       // lockstep's cut takes no more than 3
        CHECK(wotm_net::rollbackCap("no", true, true) == 0u);                                // not a number: off, as before
    }

    // With the measured rate of remote input changes q, a window of w frames rolls back on about min(1, w x q) of the frames: the mean
    // cost must fit 90% of the frame, and one rollback frame at the worst within 1.8 frames (the next frame's slack absorbs it)
    TEST(window_affordable_counts_how_often_inputs_change)
    {
        using wotm_net::FrameCosts;
        const double f60 = 1000.0 / 60.0;
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 5.5, 0.1}, f60, 3) == 3u);   // Chrome, buttons only: mean 12.6, worst 25.1
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 5.5, 0.5}, f60, 3) == 1u);   // a moving mouse: w = 2 means 19.6
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 5.5, 0.0}, f60, 3) == 3u);   // nobody moves: the worst case decides
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 9.0, 0.0}, f60, 3) == 2u);   // worst at 3: 35.6 of 30.0
        CHECK(wotm_net::affordableWindow(FrameCosts{11.1, 3.1, 3.0, 10.7, 0.1}, f60, 3) == 0u); // Firefox: 15.6 already at w = 1
        CHECK(wotm_net::affordableWindow(FrameCosts{5.8, 1.4, 1.4, 5.5, 0.1}, f60, 0) == 0u);   // rollback off
    }

    // With corrections of the sticks and the mouse waiting `defer` frames (WOTM_ROLLBACK_DEFER), those roll back a frame in `defer` but
    // go back defer - 1 frames further; a changed button still rolls back at once. The share of frames where a button changed (`buttons`,
    // 1 until measured: as many as any change) keeps a window that buttons alone overload from being chosen
    TEST(window_affordable_counts_corrections_that_wait)
    {
        using wotm_net::FrameCosts;
        const double f30 = 1000.0 / 30.0;
        const FrameCosts quiet{7.5, 0.3, 0.3, 7.5, 0.5, 0.05};   // Chrome on a quiet M1 Max, 8 monsters: sticks and mice on half the frames
        CHECK(wotm_net::affordableWindow(quiet, f30, 6) == 2u);       // corrected at once: 23.1 at 2, 30.6 at 3
        CHECK(wotm_net::affordableWindow(quiet, f30, 6, 1) == 2u);
        CHECK(wotm_net::affordableWindow(quiet, f30, 6, 3) == 4u);    // waiting 3: 26.0 at 4, 30.5 at 5
        const FrameCosts buttons{7.5, 0.3, 0.3, 7.5, 0.5, 0.5};   // every change a button: waiting saves nothing
        CHECK(wotm_net::affordableWindow(buttons, f30, 6, 3) == 2u);
        FrameCosts unmeasured{7.5, 0.3, 0.3, 7.5};                // nothing measured yet: every change counts as a button
        CHECK(wotm_net::affordableWindow(unmeasured, f30, 6, 3) == wotm_net::affordableWindow(unmeasured, f30, 6, 1));
    }

    // The window a PC declares follows what it can afford: down at once (an over-budget PC slows the match), up only after two windows in
    // a row with room (a single quiet window doesn't move it)
    TEST(window_chooser_drops_at_once_and_rises_after_two_windows)
    {
        wotm_net::WindowChooser c;
        CHECK(c.window() == 0u);
        CHECK(c.update(2) == 0u);
        CHECK(c.update(2) == 2u);   // two in a row with room
        CHECK(c.update(1) == 1u);   // down at once
        CHECK(c.update(2) == 1u);
        CHECK(c.update(1) == 1u);   // the run with room starts over
        CHECK(c.update(2) == 1u);
        CHECK(c.update(3) == 1u);   // two in a row, but after a drop it takes four
        CHECK(c.update(3) == 1u);
        CHECK(c.update(2) == 2u);   // four in a row with room: to the smallest of them
        CHECK(c.update(3) == 2u);
        CHECK(c.update(3) == 3u);   // after a rise, two again
        CHECK(c.update(0) == 0u);
    }

    // the states a device can hold: it asks the allocator for them one by one and gives each back, so a device short of memory runs with a
    // smaller cap, or none, instead of failing at its first save into the last slot (a failed wasm allocation aborts the game)
    TEST(rollback_cap_follows_the_states_a_device_can_hold)
    {
        int given = 0, back = 0, room = 5;
        auto alloc = [&](size_t) -> void * {
            if (room == 0)
                return nullptr;
            --room;
            ++given;
            return std::malloc(1);
        };
        auto release = [&](void *p) {
            ++back;
            std::free(p);
        };
        CHECK(wotm_net::blocksThatFit(9, size_t(64) << 20, alloc, release) == 5u);
        CHECK(given == 5 && back == 5);   // every block given back
        room = 20;
        CHECK(wotm_net::blocksThatFit(9, size_t(64) << 20, alloc, release) == 9u);
        CHECK(wotm_net::capThatFits(6, 9) == 6u);   // the ring's cap + 2 states and the timing one
        CHECK(wotm_net::capThatFits(6, 6) == 3u);
        CHECK(wotm_net::capThatFits(6, 4) == 1u);
        CHECK(wotm_net::capThatFits(6, 3) == 0u);   // no room for a window: rollback off
        CHECK(wotm_net::capThatFits(3, 20) == 3u);
        // a wrong stick waiting k frames (WOTM_ROLLBACK_DEFER) goes back k - 1 frames further: the ring holds cap + 1 + k states
        CHECK(wotm_net::capThatFits(6, 11, 3) == 6u);
        CHECK(wotm_net::capThatFits(6, 9, 3) == 4u);
        CHECK(wotm_net::capThatFits(6, 6, 3) == 1u);
        CHECK(wotm_net::capThatFits(6, 5, 3) == 0u);
        CHECK(wotm_net::capThatFits(6, 9, 1) == wotm_net::capThatFits(6, 9));
    }

    // the window answers a frame's cost at once, not only every 300 frames: once the last kFrames frames (played and redone on the game
    // thread) average over the frame, a jump in how often the others' inputs change (someone starts moving the mouse) drops it a frame
    // within a second instead of over-running the frame for up to 10 s
    TEST(window_overrun_is_seen_within_a_second)
    {
        const double f30 = 1000.0 / 30.0;
        wotm_net::OverrunWatch w;
        for (uint32_t k = 0; k < 100; ++k)
            CHECK(!w.add(31.5, f30));   // past the window's 90% budget but within the frame: the game keeps its pace
        bool seen = false;
        uint32_t at = 0;
        for (uint32_t k = 0; k < wotm_net::OverrunWatch::kFrames && !seen; ++k)
            seen = w.add(45.0, f30), at = k;
        CHECK(seen && at < wotm_net::OverrunWatch::kFrames);   // a played frame and two redone ones of 15 ms: seen within kFrames
        CHECK(!w.add(45.0, f30));   // seen once: it starts over, so the next drop waits for another kFrames
        wotm_net::OverrunWatch spike;
        for (uint32_t k = 0; k < 100; ++k)
            CHECK(!spike.add(k % 30 == 0 ? 60.0 : 20.0, f30));   // one long frame now and then is the next frame's slack
        wotm_net::OverrunWatch hitch;
        for (uint32_t k = 0; k < 100; ++k)
            CHECK(!hitch.add(k == 50 ? 200.0 : 25.0, f30));   // one stall (a garbage collection) among frames near the budget
    }

    // a device that affords 1, 1 and 0 by turns (Firefox on a busy Mac) keeps 0 instead of stepping its delay up and down every 30 s
    TEST(window_chooser_holds_a_window_that_flaps)
    {
        wotm_net::WindowChooser c;
        CHECK(c.update(1) == 0u);
        CHECK(c.update(1) == 1u);
        for (uint32_t k = 0; k < 12; ++k)
            CHECK(c.update(k % 3u == 0u ? 0u : 1u) == 0u);
    }

    // ---- protocol ----
    namespace p = wotm_net::proto;

    TEST(proto_join_roundtrip)
    {
        p::Join j;
        j.token = "a1b2c3";
        j.buildId = "build-xyz";
        j.configHash = "cfg-1";
        j.name = "Lane";
        const std::vector<uint8_t> bytes = p::encode(j);
        CHECK(p::typeOf(bytes) == p::Type::Join);
        p::Join back;
        CHECK(p::decode(bytes, back));
        CHECK(back.protocol == p::kProtocol && back.token == j.token && back.buildId == j.buildId && back.configHash == j.configHash &&
              back.name == j.name);
    }

    // a Hash carries at most the 256 lower and 256 upper block hashes: one with more is refused (the server compares them pairwise)
    TEST(proto_hash_refuses_more_blocks_than_the_ram_has)
    {
        p::Hash h;
        h.frame = 31, h.hash = 7, h.blocks.assign(2 * p::kHashBlocks, 9);
        p::Hash back;
        CHECK(p::decode(p::encode(h), back) && back.blocks.size() == 2 * p::kHashBlocks);
        h.blocks.push_back(9);
        CHECK(!p::decode(p::encode(h), back));
    }

    // the copy's kills and deaths travel per seat; a count past the seats a match has is refused, a truncated one too
    // #124: the step a private clock match switches to from a frame (Step), and the member's word that it has it (StepSeen); only a step
    // of 1 or 2 fields is one
    TEST(proto_step_and_step_seen_roundtrip)
    {
        p::Step back;
        CHECK(p::decode(p::encode(p::Step{900, 2}), back) && back.frame == 900 && back.step == 2);
        CHECK(!p::decode(p::encode(p::Step{900, 3}), back) && !p::decode(p::encode(p::Step{900, 0}), back));
        std::vector<uint8_t> cut = p::encode(p::Step{900, 2});
        cut.pop_back();
        CHECK(!p::decode(cut, back));
        p::StepSeen seen;
        CHECK(p::decode(p::encode(p::StepSeen{900}), seen) && seen.frame == 900);
        CHECK(p::kWireStepSwitch == 16 && p::kWireStepSwitch > p::kWireSeatsPast16);
    }

    // a spectate delay held across a switch of the step (#124) is as long in time: the frames from the switch count at their own 33.3 ms,
    // the ones before it at 16.7 ms
    TEST(proto_frames_spanning_a_delay_across_a_switch)
    {
        CHECK(p::framesSpanning(2000, 1000, 1) == 120u && p::framesSpanning(2000, 1000, 2) == 60u);
        CHECK(p::framesSpanning(2000, 1000, 2, 900, 1, 2) == 60u);    // 100 frames past the switch: 3.3 s, the delay is all at 30 Hz
        CHECK(p::framesSpanning(2000, 920, 2, 900, 1, 2) == 100u);    // 20 of them (0.67 s), then 80 at 60 Hz (1.33 s)
        CHECK(p::framesSpanning(2000, 900, 1, 900, 1, 2) == 120u);    // up to the switch frame: all before it
        CHECK(p::framesSpanning(2000, 850, 1, 900, 1, 2) == 120u);    // the switch decided, not reached
        // a limit of 5 s (watchBehindMs, clockBehindMs) right at the switch frame: still 300 frames back, the ones before it at 60 Hz
        CHECK(p::framesSpanning(5000, 1000, 2, 1000, 1, 2) == 300u && p::framesSpanning(5000, 1030, 2, 1000, 1, 2) == 270u);
    }

    TEST(proto_score_roundtrip_and_bounds)
    {
        const p::Score s{123, {2, 0, 0, 0, 1, 0, 0, 65535}, {0, 1, 0, 0, 0, 0, 2, 0}};
        p::Score back;
        CHECK(p::decode(p::encode(s), back) && back.frame == 123 && back.kills == s.kills && back.deaths == s.deaths);
        std::vector<uint8_t> hostile = p::encode(p::Score{1, {}, {}});
        hostile[5] = static_cast<uint8_t>(p::kMaxSeats + 1);   // the count after the frame
        hostile.resize(hostile.size() + 4u * (p::kMaxSeats + 1u), 0);
        CHECK(!p::decode(hostile, back));
        std::vector<uint8_t> cut = p::encode(s);
        cut.pop_back();
        CHECK(!p::decode(cut, back));
    }

    // a world of 16 seats: the copy's kills and deaths of all 16 travel
    TEST(proto_score_carries_sixteen_seats)
    {
        CHECK(p::kMaxPlayers == 16);
        p::Score s{9, std::vector<uint16_t>(16, 0), std::vector<uint16_t>(16, 0)};
        s.kills[15] = 3, s.deaths[8] = 2;
        p::Score back;
        CHECK(p::decode(p::encode(s), back) && back.kills == s.kills && back.deaths == s.deaths);
    }

    // a big-map fight of thin players may seat up to kMaxSeats (wire kWireSeatsPast16): every per-seat field carries seats past 16 and
    // no further
    TEST(proto_carries_seats_past_16_up_to_kMaxSeats)
    {
        CHECK(p::kMaxSeats == 30 && p::kMaxPlayers == 16 && p::kWire >= p::kWireSeatsPast16);
        p::Score s{9, std::vector<uint16_t>(30, 0), std::vector<uint16_t>(30, 0)};
        s.kills[29] = 4, s.deaths[20] = 1;
        p::Score sb;
        CHECK(p::decode(p::encode(s), sb) && sb.kills == s.kills && sb.deaths == s.deaths);
        p::Input in;
        in.acks.assign(30, 7u);
        in.own.player = 29;
        in.own.first = 7;
        in.own.states = {pressed(1)};
        p::Input ib;
        CHECK(p::decode(p::encode(in), ib) && ib.acks == in.acks && ib.own.player == 29);
        in.acks.assign(31, 7u);
        CHECK(!p::decode(p::encode(in), ib));
        p::ScenePart part;
        part.seat = 29, part.frame = 3, part.total = 4, part.data = {1, 2, 3, 4};
        p::ScenePart pb;
        CHECK(p::decode(p::encode(part), pb) && pb.seat == 29);
        part.seat = 30;
        CHECK(!p::decode(p::encode(part), pb));
        p::SceneSeat seat{29}, seatBack;
        CHECK(p::decode(p::encode(seat), seatBack) && seatBack.seat == 29);
        CHECK(!p::decode(p::encode(p::SceneSeat{30}), seatBack));
    }

    TEST(proto_inputs_roundtrip_with_repeated_states)
    {
        p::Inputs m;
        m.ackOwn = 41;
        p::InputRun r;
        r.player = 2;
        r.first = 37;
        for (int i = 0; i < 20; ++i)
            r.states.push_back(i < 10 ? pressed(0x4000) : PadState{});
        m.runs.push_back(r);
        const std::vector<uint8_t> bytes = p::encode(m);
        CHECK(bytes.size() == 6u + 6u + 20u + 2u * 12u);   // headers, 1 byte per state, 12 per new state (only 2 change)
        p::Inputs back;
        CHECK(p::decode(bytes, back));
        CHECK(back.ackOwn == 41u && back.runs.size() == 1u);
        CHECK(back.runs[0].player == 2 && back.runs[0].first == 37u && back.runs[0].states == r.states);
    }

    TEST(proto_input_roundtrip)
    {
        p::Input m;
        m.acks = {5, 9, 0, 12};
        m.own.player = 1;
        m.own.first = 9;
        m.own.states = {pressed(1), pressed(2), PadState{}};
        p::Input back;
        CHECK(p::decode(p::encode(m), back));
        CHECK(back.acks == m.acks && back.own.player == 1 && back.own.first == 9u && back.own.states == m.own.states);
    }

    // the modern camera's mouse motion is part of the player's input (every PC turns that player's camera by the same amount)
    TEST(proto_mouse_motion_travels_with_the_input)
    {
        PadState moved;
        moved.mouseX = -300;
        moved.mouseY = 7;
        CHECK(moved != PadState{});
        PadState extreme = moved;
        extreme.mouseX = 32767;
        extreme.mouseY = -32768;
        p::Input m;
        m.own.player = 0;
        m.own.first = 3;
        m.own.states = {moved, moved, PadState{}, extreme};
        p::Input back;
        CHECK(p::decode(p::encode(m), back));
        CHECK(back.own.states == m.own.states);
        CHECK(back.own.states[0].mouseX == -300 && back.own.states[0].mouseY == 7);
        CHECK(back.own.states[3].mouseX == 32767 && back.own.states[3].mouseY == -32768);
    }

    // the sender's packed camera settings (wotm_camsettings.hpp) travel too: every PC scales that player's camera with them
    TEST(proto_camera_settings_travel_with_the_input)
    {
        PadState withCam;
        withCam.cam = 0x00A7u;
        CHECK(withCam != PadState{});   // a settings change alone is a new state
        PadState all = withCam;
        all.cam = 0xFFFFu;
        p::Input m;
        m.own.player = 1;
        m.own.first = 0;
        m.own.states = {withCam, withCam, all, PadState{}};
        p::Input back;
        CHECK(p::decode(p::encode(m), back));
        CHECK(back.own.states == m.own.states);
        CHECK(back.own.states[0].cam == 0x00A7u && back.own.states[2].cam == 0xFFFFu && back.own.states[3].cam == 0u);
    }

    TEST(proto_control_messages_roundtrip)
    {
        p::Welcome w{3, 4};
        p::Welcome wb;
        CHECK(p::decode(p::encode(w), wb) && wb.player == 3 && wb.players == 4);
        p::Start s;
        s.delay = 4;
        s.names = {"a", "b"};
        p::Start sb;
        CHECK(p::decode(p::encode(s), sb) && sb.delay == 4u && sb.names == s.names);
        p::Hash h{120, 0x1122334455667788ull};
        p::Hash hb;
        CHECK(p::decode(p::encode(h), hb) && hb.frame == 120u && hb.hash == h.hash && hb.blocks.empty());
        h.blocks = {1, 2, 0xffffffffffffffffull};
        CHECK(p::decode(p::encode(h), hb) && hb.frame == 120u && hb.hash == h.hash && hb.blocks == h.blocks);
        p::Drop d{1, 77};
        p::Drop db;
        CHECK(p::decode(p::encode(d), db) && db.player == 1 && db.frame == 77u);
        p::Desync x{90, "player 2 differs"};
        p::Desync xb;
        CHECK(p::decode(p::encode(x), xb) && xb.frame == 90u && xb.detail == x.detail);
        p::Reject r{"different version"};
        p::Reject rb;
        CHECK(p::decode(p::encode(r), rb) && rb.reason == r.reason);
    }

    TEST(proto_truncated_message_is_rejected)
    {
        p::Inputs m;
        p::InputRun r;
        r.states = {pressed(3), pressed(4)};
        m.runs.push_back(r);
        std::vector<uint8_t> bytes = p::encode(m);
        bytes.resize(bytes.size() - 2);
        p::Inputs back;
        CHECK(!p::decode(bytes, back));
        p::Join j;
        CHECK(!p::decode(bytes, j));   // wrong type
    }

    TEST(proto_player_delay_covers_its_path_to_the_slowest_other)
    {
        // a player's input goes to the server and from there to each other player: half its own round trip plus half the slowest
        // other's, plus a few ms of margin, in frames
        const double f60 = 1000.0 / 60.0, f30 = 1000.0 / 30.0;
        CHECK(p::playerDelay({20, 20}, 0, f60) == 2u);     // 20 + 3 = 23 ms = 1.4 frames
        CHECK(p::playerDelay({60, 60}, 1, f60) == 4u);     // 63 ms = 3.8 frames
        CHECK(p::playerDelay({120, 120}, 0, f60) == 8u);   // 123 ms = 7.4 frames
        CHECK(p::playerDelay({100, 60}, 0, f60) == 5u);    // (100 + 60) / 2 + 3 = 83 ms
        // with two slow players, the fast ones only wait for the slow path
        CHECK(p::playerDelay({20, 20, 120, 120}, 0, f30) == 3u);   // 73 ms
        CHECK(p::playerDelay({20, 20, 120, 120}, 2, f30) == 4u);   // 123 ms
        CHECK(p::playerDelay({0, 0}, 0, f60) == 1u);               // floor
        CHECK(p::playerDelay({2000, 2000}, 0, f60) == 15u);        // ceiling
        CHECK(p::playerDelay({40}, 0, f60) == 1u);                 // nobody else to reach
        CHECK(p::startDelay({20, 20, 120, 120}, f30) == 4u);       // everyone starts at the largest
        CHECK(p::startDelay({0, 0}, f60) == 2u);   // at least 2: a browser ping may not be measured yet (0), the advice lowers it later
    }

    // the advice rises as soon as the path needs another frame, and falls once the path leaves kDelayFallMarginFrames to spare at the
    // lower delay, so a ping sitting on a frame boundary does not move the delay back and forth while regional pings recover promptly
    TEST(proto_advice_rises_at_once_and_falls_with_margin_to_spare)
    {
        const double f60 = 1000.0 / 60.0;
        CHECK(p::adviseDelay(2, {32, 32}, 0, f60) == 3u);   // 35 ms = 2.10 frames: rises
        CHECK(p::adviseDelay(3, {29, 29}, 0, f60) == 3u);   // 32 ms = 1.92 frames: within 0.2-frame margin of boundary, holds
        CHECK(p::adviseDelay(3, {20, 20}, 0, f60) == 2u);   // 23 ms = 1.38 frames: falls
        CHECK(p::adviseDelay(4, {45, 45}, 0, f60) == 4u);   // 48 ms = 2.88 frames: within 0.2-frame margin of 3/4 boundary, holds
        CHECK(p::adviseDelay(4, {42, 42}, 0, f60) == 3u);   // 45 ms = 2.70 frames: 0.30 frames spare, drops from 4 to 3
        CHECK(p::adviseDelay(9, {20, 20}, 0, f60) == 2u);   // a large fall goes straight to the target
        CHECK(p::adviseDelay(3, {40}, 0, f60) == 1u);       // nobody else to reach
    }

    // The delay rises for the round trip a player has 4/5 of the time (the last 16 samples, 8 s at the server's 500 ms): a spike shorter
    // than that costs a short wait instead of raising everyone's delay, and a lasting rise counts within 2 s. It falls only once at
    // most one high sample is left, so spikes that keep coming hold it up instead of moving it up and down. The first samples count at
    // their high end.
    TEST(proto_rtt_window_rises_for_four_fifths_and_falls_for_all_but_one)
    {
        p::RttWindow w;
        CHECK(w.riseLevel() == 0u && w.fallLevel() == 0u);
        w.add(40);
        w.add(90);
        w.add(50);
        CHECK(w.riseLevel() == 90u && w.fallLevel() == 90u);
        for (size_t i = 0; i < p::RttWindow::kSamples; ++i)
            w.add(60);
        CHECK(w.riseLevel() == 60u);
        for (int i = 0; i < 3; ++i)
            w.add(230);   // 68LN: one player's ping spikes to 130 to 230 ms every few seconds
        CHECK(w.riseLevel() == 60u);   // three spikes in 8 s: no rise
        w.add(230);
        CHECK(w.riseLevel() == 230u && w.fallLevel() == 230u);   // a fourth: 2 s of it in 8 s is the player's ping now
        for (int i = 0; i < 13; ++i)
            w.add(60);
        CHECK(w.riseLevel() == 60u && w.fallLevel() == 230u);   // three left: no new rise, but no fall yet
        for (int i = 0; i < 2; ++i)
            w.add(60);
        CHECK(w.fallLevel() == 60u);   // one left: the delay may fall
    }

    // the advice rises for the rise levels and falls only as far as the fall levels allow
    TEST(proto_advice_rises_for_the_rise_level_and_falls_for_the_fall_level)
    {
        const double f30 = 1000.0 / 30.0;
        CHECK(p::adviseDelay(2, {230, 60}, {230, 60}, 1, f30) == 5u);   // (60 + 230) / 2 + 3 = 148 ms
        CHECK(p::adviseDelay(5, {60, 60}, {230, 60}, 1, f30) == 5u);    // the spikes keep coming: it stays
        CHECK(p::adviseDelay(5, {60, 60}, {60, 60}, 1, f30) == 3u);     // they stopped: 63 ms is 1.89 frames, within margin of 2/3 boundary
        CHECK(p::adviseDelay(5, {55, 55}, {55, 55}, 1, f30) == 2u);     // 58 ms is 1.74 frames: 0.26 frames spare, drops to 2
    }

    TEST(proto_pace_roundtrip)
    {
        p::Pace a{7};
        p::Pace b;
        CHECK(p::decode(p::encode(a), b) && b.delay == 7u);
        CHECK(p::typeOf(p::encode(a)) == p::Type::Pace);
    }

    TEST(proto_window_roundtrip)
    {
        p::Window a{2};
        p::Window b;
        CHECK(p::decode(p::encode(a), b) && b.frames == 2u);
        CHECK(p::typeOf(p::encode(a)) == p::Type::Window);
    }

    // a window over the most a PC may declare (on the server clock, where a window lowers only its own delay) reads as that most
    TEST(proto_window_is_capped_when_read)
    {
        p::Window b;
        CHECK(p::decode(p::encode(p::Window{200}), b) && b.frames == p::kMaxClockWindow);
        CHECK(p::decode(p::encode(p::Window{p::kMaxClockWindow}), b) && b.frames == p::kMaxClockWindow);
        CHECK(p::decode(p::encode(p::Window{5}), b) && b.frames == 5u);
    }

    // A player's input applied k frames sooner reaches every other PC k frames late, and those PCs redo the frames: the cut is the
    // smallest budget among the other players still in the match (none declared, or nobody else: no cut), and a delay never goes under 1
    TEST(proto_delay_cut_is_the_smallest_budget_of_the_others)
    {
        CHECK(p::delayCut({0, 1}, {true, true}, 0) == 1u);
        CHECK(p::delayCut({0, 1}, {true, true}, 1) == 0u);
        CHECK(p::delayCut({2, 1, 3}, {true, true, true}, 0) == 1u);
        CHECK(p::delayCut({2, 1, 3}, {true, false, true}, 0) == 3u);   // player 2 left: only player 3 absorbs it
        CHECK(p::delayCut({2}, {true}, 0) == 0u);                       // alone
        CHECK(p::delayCut({2, 2}, {true, false}, 0) == 0u);
        CHECK(p::delayCut({0, 6, 5}, {true, true, true}, 0) == p::kMaxWindow);   // lockstep cuts by 3 at most: one PC can't cut everyone else's delay to 1
        CHECK(p::cutDelay(5, 2) == 3u);
        CHECK(p::cutDelay(2, 2) == 1u);
        CHECK(p::cutDelay(1, 3) == 1u);
        CHECK(p::cutDelay(4, 0) == 4u);
    }

    // a world fight's bot seats change the game (who the AI drives), so they are in the config hash; a mid-fight join is one PC's own
    // and is not (the joiner and the members run the same fight)
    TEST(confighash_covers_a_world_fights_bot_seats_and_not_a_join)
    {
        auto text = [](const char *bots, const char *join) {
            return wotm_net::confighash::envText([&](const char *name) -> const char * {
                if (std::string(name) == "WOTM_NETBOTS")
                    return bots;
                if (std::string(name) == "WOTM_NETJOIN")
                    return join;
                return nullptr;
            });
        };
        CHECK(text("1,2,3", nullptr) != text("1,2,4", nullptr));
        CHECK(text("1,2,3", nullptr) == text("1,2,3", "1"));
    }

    // ---- mid-fight drop-in messages: snapshot ask, snapshot parts, ready, takeover ----

    TEST(proto_drop_in_messages_roundtrip)
    {
        p::SnapshotAsk ask{4321}, ask2;
        CHECK(p::decode(p::encode(ask), ask2) && ask2.frame == 4321u && p::typeOf(p::encode(ask)) == p::Type::SnapshotAsk);
        p::Ready ready{900}, ready2;
        CHECK(p::decode(p::encode(ready), ready2) && ready2.frame == 900u && p::typeOf(p::encode(ready)) == p::Type::Ready);
        p::Takeover take{950}, take2;
        CHECK(p::decode(p::encode(take), take2) && take2.frame == 950u && p::typeOf(p::encode(take)) == p::Type::Takeover);
        p::SnapshotPart part{4330, 70000, 65536, {}}, part2;
        part.data.assign(4464, 0x5A);
        CHECK(p::decode(p::encode(part), part2) && p::typeOf(p::encode(part)) == p::Type::SnapshotPart);
        CHECK(part2.frame == 4330u && part2.total == 70000u && part2.offset == 65536u && part2.data == part.data);
    }

    // a snapshot comes from another player's machine: a part past its total, a total over the limit or a part over its size is refused
    TEST(proto_snapshot_part_bounds_are_checked_when_read)
    {
        p::SnapshotPart out;
        p::SnapshotPart past{1, 1000, 900, std::vector<uint8_t>(200, 1)};
        CHECK(!p::decode(p::encode(past), out));
        p::SnapshotPart huge{1, p::kMaxSnapshot + 1u, 0, std::vector<uint8_t>(10, 1)};
        CHECK(!p::decode(p::encode(huge), out));
        p::SnapshotPart big{1, p::kMaxSnapshot, 0, std::vector<uint8_t>(p::kSnapshotPartBytes + 1u, 1)};
        CHECK(!p::decode(p::encode(big), out));
        p::SnapshotPart last{1, 1000, 900, std::vector<uint8_t>(100, 1)};
        CHECK(p::decode(p::encode(last), out) && out.data.size() == 100u);
        std::vector<uint8_t> cut = p::encode(last);
        cut.pop_back();
        CHECK(!p::decode(cut, out));
    }

    // a frame of the copy's drawing travels in parts like a saved state, the whole at most kMaxScene: the reader refuses past those
    TEST(proto_scene_part_bounds_are_checked_when_read)
    {
        p::ScenePart out;
        p::ScenePart past{1, 1000, 900, std::vector<uint8_t>(200, 1)};
        CHECK(!p::decode(p::encode(past), out));
        p::ScenePart huge{1, p::kMaxScene + 1u, 0, std::vector<uint8_t>(10, 1)};
        CHECK(!p::decode(p::encode(huge), out));
        p::ScenePart big{1, p::kMaxScene, 0, std::vector<uint8_t>(p::kSnapshotPartBytes + 1u, 1)};
        CHECK(!p::decode(p::encode(big), out));
        p::ScenePart last{7, 1000, 900, std::vector<uint8_t>(100, 3), 5};
        CHECK(p::decode(p::encode(last), out) && out.frame == 7u && out.total == 1000u && out.offset == 900u && out.data == last.data &&
              out.seat == 5u);
        std::vector<uint8_t> cut = p::encode(last);
        cut.pop_back();
        CHECK(!p::decode(cut, out));
        p::ScenePart noSeat{7, 1000, 900, std::vector<uint8_t>(100, 3), p::kMaxSeats};   // a seat the fight cannot have
        CHECK(!p::decode(p::encode(noSeat), out));
    }

    // a thin spectator says the seat it follows, and the server tells its copy every seat followed
    TEST(proto_scene_seats_round_trip)
    {
        p::SceneSeat a;
        CHECK(p::decode(p::encode(p::SceneSeat{6}), a) && a.seat == 6u);
        CHECK(p::decode(p::encode(p::SceneSeat{12}), a) && a.seat == 12u);   // a seat past 8 (kWireWideSeats)
        CHECK(!p::decode(p::encode(p::SceneSeat{p::kMaxSeats}), a));   // a seat the fight cannot have
        p::SceneSeats m;
        CHECK(p::decode(p::encode(p::SceneSeats{0x85}), m) && m.seats == 0x85u);
        // seats 1 to 8 alone go in the one byte a copy below kWireWideSeats reads; seats past 8 add the whole mask after it
        CHECK(p::encode(p::SceneSeats{0x85}).size() == 2u);
        CHECK(p::decode(p::encode(p::SceneSeats{0x80001085u}), m) && m.seats == 0x80001085u);
        CHECK(p::kSceneSeats == 32);
        // hostile bytes: the whole mask must follow the byte whole, agree with it and end the message
        const auto t = static_cast<uint8_t>(p::Type::SceneSeats);
        CHECK(p::decode(std::vector<uint8_t>{t, 0x85}, m) && m.seats == 0x85u);
        CHECK(!p::decode(std::vector<uint8_t>{t}, m));
        CHECK(!p::decode(std::vector<uint8_t>{t, 0x85, 0x85, 0x10}, m));   // a mask cut short
        CHECK(!p::decode(std::vector<uint8_t>{t, 0x85, 0x84, 0x10, 0, 0}, m));   // its first byte not the byte before it
        CHECK(!p::decode(std::vector<uint8_t>{t, 0x85, 0x85, 0x10, 0, 0, 7}, m));   // more after it
        // a match connection says its wire level (a copy that says none is below kWireWideSeats)
        p::WireLevel w;
        CHECK(p::decode(p::encode(p::WireLevel{static_cast<uint8_t>(p::kWire)}), w) && w.level == p::kWire);
    }

    // a frame of drawing like the copy's, `n` bytes: mostly what the frame before had (not compressible alone), a little moved
    std::vector<uint8_t> drawingOf(uint32_t f, size_t n = 60000)
    {
        std::vector<uint8_t> b(n);
        uint32_t x = 2463534242u;   // the static part: the same every frame, not compressible alone (xorshift32)
        for (size_t i = 0; i < b.size(); ++i)
        {
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            b[i] = static_cast<uint8_t>(x >> 24);
        }
        for (size_t i = 0; i < 2000; ++i)
            b[(i * 29 + f * 7) % b.size()] = static_cast<uint8_t>(f + i);   // what moved
        return b;
    }

    constexpr size_t kStatezipGoldenSize = 371523;        // pack(stateLike(1 MiB)): its size and FNV-1a hash, the same on every machine
    constexpr uint64_t kStatezipGoldenHash = 0x2cd558e1e8cdb516ull;

    // a drop-in state's stand-in for wotm_net_statezip.hpp's tests: `n` bytes like RAM pages (runs of one value, counters, noise), the
    // same on every machine
    std::vector<uint8_t> stateLike(size_t n)
    {
        std::vector<uint8_t> v(n);
        uint32_t x = 12345;
        for (size_t i = 0; i < n; ++i)
        {
            x = x * 1103515245u + 12345u;
            const size_t page = i / 4096;
            v[i] = page % 3 == 0 ? 0 : page % 3 == 1 ? static_cast<uint8_t>(i / 16) : static_cast<uint8_t>(x >> 24);
        }
        return v;
    }

    // unpacks all of `packed` (as MatchClient does, in steps of `step` bytes): the state, or empty with `why`
    std::vector<uint8_t> unpackAll(const std::vector<uint8_t> &packed, size_t maxRaw, std::string &why, size_t step = 64 * 1024)
    {
        wotm_net::statezip::Unpacker u;
        if (!u.start(packed.data(), packed.size(), maxRaw, why))
            return {};
        for (;;)
        {
            const auto s = u.step(step);
            if (s == wotm_net::statezip::Unpacker::Step::Done)
                return u.take();
            if (s == wotm_net::statezip::Unpacker::Step::Failed)
            {
                why = u.why();
                return {};
            }
        }
    }

    // a drop-in state goes compressed (wotm_net_statezip.hpp): it comes back byte for byte, in whatever steps it is unpacked, empty
    // included, and far smaller than raw
    TEST(statezip_round_trip_is_exact)
    {
        for (const size_t n : {size_t(0), size_t(1), size_t(4096), size_t(3) << 20})
        {
            const std::vector<uint8_t> raw = stateLike(n);
            const std::vector<uint8_t> packed = wotm_net::statezip::pack(raw);
            std::string why;
            for (const size_t step : {size_t(1000), size_t(1) << 20})
                CHECK(unpackAll(packed, wotm_net::proto::kMaxSnapshot, why, step) == raw && why.empty());
            if (n == (size_t(3) << 20))
                CHECK(packed.size() < raw.size() / 2);
        }
    }

    // two donors pack the same state to the same bytes (the server compares their copies byte for byte, and a member may be a browser
    // and the other a native game or the server's copy): the packing is one fixed setting of one vendored zstd, so its bytes are the same
    // on every machine this suite runs on (Linux, Windows, macOS, wasm), which the hash below holds to
    TEST(statezip_packs_the_same_state_to_the_same_bytes_on_every_machine)
    {
        const std::vector<uint8_t> raw = stateLike(size_t(1) << 20);
        const std::vector<uint8_t> a = wotm_net::statezip::pack(raw), b = wotm_net::statezip::pack(raw);
        CHECK(a == b);
        uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a
        for (const uint8_t c : a)
            h = (h ^ c) * 0x100000001b3ull;
        CHECK(a.size() == kStatezipGoldenSize && h == kStatezipGoldenHash);
        if (a.size() != kStatezipGoldenSize || h != kStatezipGoldenHash)
            std::printf("  statezip golden: size %zu hash 0x%016llx\n", a.size(), static_cast<unsigned long long>(h));
    }

    // the bytes come from another player: a stream cut short, corrupt, of more than one frame, not a stream, or opening to more than the
    // limit is refused, the last before anything is made for it
    TEST(statezip_refuses_cut_corrupt_and_oversized_streams)
    {
        const std::vector<uint8_t> raw = stateLike(size_t(1) << 20);
        const std::vector<uint8_t> packed = wotm_net::statezip::pack(raw);
        std::string why;
        std::vector<uint8_t> cut(packed.begin(), packed.begin() + ptrdiff_t(packed.size() / 2));
        CHECK(unpackAll(cut, wotm_net::proto::kMaxSnapshot, why).empty() && !why.empty());
        std::vector<uint8_t> corrupt = packed;
        corrupt[corrupt.size() / 2] ^= 0x5A;
        why.clear();
        CHECK(unpackAll(corrupt, wotm_net::proto::kMaxSnapshot, why).empty() && !why.empty());
        std::vector<uint8_t> twice = packed;
        twice.insert(twice.end(), packed.begin(), packed.end());
        why.clear();
        CHECK(unpackAll(twice, wotm_net::proto::kMaxSnapshot, why).empty() && !why.empty());
        const std::vector<uint8_t> notOne = {'W', 'D', 'I', '2', 0, 0, 0, 0};
        why.clear();
        CHECK(unpackAll(notOne, wotm_net::proto::kMaxSnapshot, why).empty() && !why.empty());
        const std::vector<uint8_t> skippable = {0x50, 0x2A, 0x4D, 0x18, 0, 0, 0, 0};   // a zstd skippable frame: no state in it
        why.clear();
        CHECK(unpackAll(skippable, wotm_net::proto::kMaxSnapshot, why).empty() && why == "not a packed state");
        {
            wotm_net::statezip::Unpacker failed;   // what a failed unpacking made is let go at once
            std::vector<uint8_t> corrupt2 = packed;
            corrupt2[corrupt2.size() / 2] ^= 0x5A;
            CHECK(failed.start(corrupt2.data(), corrupt2.size(), wotm_net::proto::kMaxSnapshot, why));
            auto s = wotm_net::statezip::Unpacker::Step::More;
            while (s == wotm_net::statezip::Unpacker::Step::More)
                s = failed.step(64 * 1024);
            CHECK(s == wotm_net::statezip::Unpacker::Step::Failed && failed.madeBytes() == 0);
        }
        wotm_net::statezip::Unpacker u;   // a size past the limit: refused at the start, nothing made
        why.clear();
        CHECK(!u.start(packed.data(), packed.size(), raw.size() - 1, why) && !why.empty() && u.madeBytes() == 0);
        CHECK(u.start(packed.data(), packed.size(), raw.size(), why) && u.madeBytes() == raw.size());
    }

    // the stream to a thin spectator: the first frame alone, then each against the one before, back byte for byte; a frame against the
    // one before is far smaller than alone
    TEST(scenezip_packs_each_frame_against_the_one_before)
    {
        wotm_net::scenezip::Packer pack;
        wotm_net::scenezip::Unpacker unpack;
        std::vector<uint8_t> msg, raw;
        size_t first = 0, later = 0;
        for (uint32_t f = 10; f < 20; ++f)
        {
            CHECK(pack.pack(f, drawingOf(f), msg));
            (f == 10 ? first : later) += msg.size();
            CHECK(unpack.unpack(f, msg, raw) && raw == drawingOf(f));
        }
        CHECK(later / 9 * 4 < first);
        CHECK(first < 70000u);
    }

    // a reader that lacks the frame a message is packed against refuses it until the next one packed alone (one every kKeyEvery)
    TEST(scenezip_refuses_a_frame_against_one_it_does_not_have)
    {
        wotm_net::scenezip::Packer pack;
        wotm_net::scenezip::Unpacker unpack;
        std::vector<uint8_t> msg, raw;
        CHECK(pack.pack(1, drawingOf(1), msg) && unpack.unpack(1, msg, raw));
        CHECK(pack.pack(2, drawingOf(2), msg));   // this one is lost
        CHECK(pack.pack(3, drawingOf(3), msg) && !unpack.unpack(3, msg, raw));
        bool back = false;
        for (uint32_t f = 4; f < 4 + wotm_net::scenezip::kKeyEvery && !back; ++f)
            back = pack.pack(f, drawingOf(f), msg) && unpack.unpack(f, msg, raw) && raw == drawingOf(f);
        CHECK(back);
    }

    // bytes that are no packed frame (cut, garbage, a size past kMaxScene) are refused, and the reader's base stays as it was
    TEST(scenezip_refuses_bad_bytes)
    {
        wotm_net::scenezip::Packer pack;
        wotm_net::scenezip::Unpacker unpack;
        std::vector<uint8_t> msg, raw;
        CHECK(pack.pack(1, drawingOf(1), msg) && unpack.unpack(1, msg, raw));
        CHECK(pack.pack(2, drawingOf(2), msg));
        std::vector<uint8_t> cut(msg.begin(), msg.begin() + static_cast<std::ptrdiff_t>(msg.size() / 2));
        CHECK(!unpack.unpack(2, cut, raw));
        std::vector<uint8_t> big = msg;
        big[5] = 0xFF, big[6] = 0xFF, big[7] = 0xFF, big[8] = 0x7F;   // the size it says it opens to
        CHECK(!unpack.unpack(2, big, raw));
        CHECK(!unpack.unpack(2, std::vector<uint8_t>(40, 7), raw) && !unpack.unpack(2, {}, raw));
        CHECK(unpack.unpack(2, msg, raw) && raw == drawingOf(2));   // the real one still opens: the base did not move
    }

    // a frame splits into parts in order, and they put it back together; a part of a newer frame drops an older one still coming, and
    // a part out of place (a gap, another total) drops the frame
    TEST(proto_scene_parts_split_and_assemble_newest_first)
    {
        std::vector<uint8_t> a(70000), b(100);
        for (size_t i = 0; i < a.size(); ++i)
            a[i] = static_cast<uint8_t>(i * 13 + 1);
        const std::vector<p::ScenePart> pa = p::splitScene(5, a), pb = p::splitScene(6, b);
        CHECK(pa.size() == 3u && pb.size() == 1u && pa[2].offset == 2u * p::kSnapshotPartBytes);
        p::SceneAssembly s;
        uint32_t frame = 0;
        std::vector<uint8_t> got;
        CHECK(!s.add(pa[0]) && !s.add(pa[1]) && s.add(pa[2]) && s.take(frame, got) && frame == 5u && got == a);
        CHECK(!s.take(frame, got));   // taken: nothing newer
        CHECK(!s.add(pa[0]) && s.add(pb[0]) && s.take(frame, got) && frame == 6u && got == b);   // 5 again: already taken
        CHECK(!s.add(pa[0]) && !s.add(pa[2]) && !s.add(pa[1]));   // older than the newest taken
        const std::vector<p::ScenePart> p7 = p::splitScene(7, a), p8 = p::splitScene(8, b);
        CHECK(!s.add(p7[0]) && s.add(p8[0]) && !s.add(p7[1]) && !s.add(p7[2]));   // 8 starts while 7 is arriving: 7 is dropped
        CHECK(s.take(frame, got) && frame == 8u && got == b && !s.take(frame, got));
        p::SceneAssembly t;
        CHECK(!t.add(pa[0]) && !t.add(pa[2]) && !t.add(pa[1]) && !t.take(frame, got));   // the gap: no frame
        p::ScenePart other = pa[1];
        other.total += 1u;
        CHECK(!t.add(pa[0]) && !t.add(other) && !t.add(pa[2]) && !t.take(frame, got));   // another total: no frame
    }

    TEST(proto_rtt_roundtrip)
    {
        p::Rtt a{187};
        p::Rtt b;
        CHECK(p::decode(p::encode(a), b) && b.ms == 187u);
        CHECK(p::typeOf(p::encode(a)) == p::Type::Rtt);
    }

    TEST(lobby_lines_split_words_and_key_values)
    {
        const std::vector<std::string> w = p::words("JOIN 1 Lane 3");
        CHECK(w.size() == 4u && w[0] == "JOIN" && w[3] == "3");
        const std::map<std::string, std::string> kv = p::keyValues({"MATCH", "players=2", "seed=99", "monsters=3,1"});
        CHECK(kv.at("players") == "2" && kv.at("seed") == "99" && kv.at("monsters") == "3,1" && kv.count("MATCH") == 0u);
        CHECK(p::cleanName("La ne<>!_9-xyzxyzxyzxyzxyz") == "Lane_9-xyzxyzxyz");   // 16 characters at most
        CHECK(p::cleanName("   ").empty());
    }

    // ---- real server and client on localhost ----
    using wotm_net::ClientConfig;
    using wotm_net::LineSocket;
    using wotm_net::LobbyClient;
    using wotm_net::matchEnv;
    using wotm_net::MatchClient;
    using wotm_net::Server;
    using wotm_net::ServerConfig;
    using Status = wotm_net::MatchClient::Status;

    uint16_t g_nextPort = 27770;

    // The lines the servers under test logged during the test running now (ServerConfig::logSink), kLines at most (the newest): main
    // prints them when the test fails, so a failure on a CI runner, which runs without WOTM_NET_TEST_LOG, still says what the server did
    class TestLog
    {
    public:
        static constexpr size_t kLines = 3000;
        static TestLog &get()
        {
            static TestLog t;
            return t;
        }
        void add(const std::string &line)
        {
            std::lock_guard<std::mutex> lk(mu_);
            lines_.push_back(line);
            if (lines_.size() > kLines)
                lines_.pop_front(), ++dropped_;
        }
        void clear()
        {
            std::lock_guard<std::mutex> lk(mu_);
            lines_.clear(), dropped_ = 0;
        }
        void print()
        {
            std::lock_guard<std::mutex> lk(mu_);
            std::printf("  the servers' log of this test (%zu line(s)%s):\n", lines_.size(),
                        dropped_ ? (", the first " + std::to_string(dropped_) + " left out").c_str() : "");
            for (const std::string &l : lines_)
                std::printf("    %s\n", l.c_str());
        }

    private:
        std::mutex mu_;
        std::deque<std::string> lines_;
        size_t dropped_ = 0;
    };

    // server running on a thread for the duration of the test
    struct RunningServer
    {
        Server server;
        std::atomic<bool> stop{false};
        std::atomic<int> pauseMs{0};   // the server loop sleeps this long once (a stall of the server's own)
        std::thread thread;
        bool ok = false;
        static constexpr int kServerPace = -1;   // pollMs: wait as wotm_server does (kIdleWaitMs while idle, else kBusyWaitMs)
        // `pollMs`: how long each Server::poll may wait for something to arrive; with `idleMs` > 0 it waits that long instead while
        // the server is idle
        explicit RunningServer(ServerConfig c, int pollMs = 1, int idleMs = 0) : server(withQuiet(c))
        {
            std::string err;
            ok = server.start(err);
            if (!ok)
                std::printf("  server failed to start: %s\n", err.c_str());
            if (pollMs == kServerPace)
                pollMs = Server::kBusyWaitMs, idleMs = Server::kIdleWaitMs;
            thread = std::thread([this, pollMs, idleMs] {
                while (!stop)
                {
                    if (const int ms = pauseMs.exchange(0); ms > 0)   // a stalled server: nothing is read or sent meanwhile
                        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                    server.poll(idleMs > 0 && server.idle() ? idleMs : pollMs);
                }
            });
        }
        // stops polling, so the test thread may look at the server
        void halt()
        {
            stop = true;
            if (thread.joinable())
                thread.join();
        }
        ~RunningServer() { halt(); }
        // WOTM_NET_TEST_LOG=1: the servers under test log to stdout (to see what a failing test did); without it their lines are kept for
        // a failing test (TestLog)
        static ServerConfig withQuiet(ServerConfig c)
        {
            c.log = std::getenv("WOTM_NET_TEST_LOG") != nullptr;
            if (!c.log && !c.logSink)
                c.logSink = [](const std::string &line) { TestLog::get().add(line); };
            return c;
        }
    };

    // freePort claims the ports it hands out a block at a time, kPortBlock ports to a lock held until this process exits: several
    // agents run wotm_net_test at once on one machine, every run walks the same ports, and a port two runs both found free ends up with
    // one run's server and the other's 127.0.0.1 listener (the WebSocket and copy listeners), which takes the connections to 127.0.0.1
    constexpr uint16_t kPortBlock = 100;

#ifndef _WIN32
    // the file whose lock claims the block of `port`
    std::string portClaimPath(uint16_t port)
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "wotm_net_test_ports";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return (dir / std::to_string(port / kPortBlock)).string();
    }

    // whether the block of `port` is this process's: claimed now, or before (the lock goes when the process ends, however it ends)
    bool claimPort(uint16_t port)
    {
        static std::set<uint16_t> claimed;
        if (claimed.count(port / kPortBlock))
            return true;
        const int fd = ::open(portClaimPath(port).c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
        if (fd < 0)
            return false;
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0)
        {
            ::close(fd);
            return false;
        }
        claimed.insert(port / kPortBlock);   // the descriptor stays open: it is the claim
        return true;
    }
#else
    // the same claim on Windows: the block's file opened with no sharing, kept open until this process exits (the shards of one run
    // and other agents' runs then never hand out the same port)
    bool claimPort(uint16_t port)
    {
        static std::set<uint16_t> claimed;
        if (claimed.count(port / kPortBlock))
            return true;
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "wotm_net_test_ports";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const HANDLE h = CreateFileW((dir / std::to_wstring(port / kPortBlock)).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        claimed.insert(port / kPortBlock);   // the handle stays open: it is the claim
        return true;
    }
#endif

    // a port free on TCP (0.0.0.0 and 127.0.0.1) and UDP (an earlier test process that is still shutting down may be holding its
    // ports), in a block this process claimed (another run's block is skipped whole)
    uint16_t freePort()
    {
        for (int tries = 0; tries < 200; ++tries)
        {
            const uint16_t port = g_nextPort++;
            if (!claimPort(port))
            {
                g_nextPort = static_cast<uint16_t>((port / kPortBlock + 1) * kPortBlock);
                continue;
            }
            // with SO_REUSEADDR the 0.0.0.0 bind doesn't see a listener on 127.0.0.1 alone; one at a time, because Linux refuses
            // 127.0.0.1 while this process still listens on 0.0.0.0
            auto listenable = [port](const char *address) { return wotm_net::Listener().listen(port, address); };
            if (!listenable(nullptr) || !listenable("127.0.0.1"))
                continue;
            const wotm_net::SocketHandle udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            a.sin_port = htons(port);
            const bool ok = udp != wotm_net::kNoSocket && bind(udp, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
            if (udp != wotm_net::kNoSocket)
                wotm_net::closeSocket(udp);
            if (ok)
                return port;
        }
        return g_nextPort++;
    }

    ServerConfig testConfig()
    {
        ServerConfig c;
        c.port = freePort();
        c.startWaitMs = 100;
        return c;
    }

    // freePort never hands out a port someone holds on 127.0.0.1, nor one in a block another test process claimed. Not on Windows,
    // whose SO_REUSEADDR lets a bind share a port anyone holds (no probe sees a holder there) and which has no claims
    TEST(free_port_skips_ports_held_on_loopback_or_claimed_by_another_test_process)
    {
        // other runs at once may hold the next blocks: the checks start at the start of a block, so ten ports stay inside it
        auto nextBlock = [](uint16_t port) { return static_cast<uint16_t>((port / kPortBlock + 1) * kPortBlock); };
        uint16_t first = nextBlock(g_nextPort);
        for (int i = 0; i < 50 && !claimPort(first); ++i)
            first = nextBlock(first);
        g_nextPort = first;
        CHECK(freePort() < first + 10u);   // a free port passes its own probes (a few may be held by other programs)
#ifndef _WIN32
        wotm_net::Listener loopback;
        const uint16_t held = g_nextPort;
        CHECK(loopback.listen(held, "127.0.0.1"));
        CHECK(freePort() != held);
        // a block nobody holds, this process included, locked here as another process would hold it
        uint16_t claimed = nextBlock(g_nextPort);
        int fd = -1;
        for (int i = 0; i < 50; ++i, claimed = nextBlock(claimed))
        {
            fd = ::open(portClaimPath(claimed).c_str(), O_CREAT | O_RDWR, 0644);
            if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0)
                break;
            if (fd >= 0)
                ::close(fd);
            fd = -1;
        }
        CHECK(fd >= 0);
        g_nextPort = claimed;
        CHECK(freePort() >= claimed + kPortBlock);
        if (fd >= 0)
            ::close(fd);
#endif
    }

    // ---- a loaded machine stops a whole process now and then for seconds (the server's thread under test with it) ----

    std::atomic<const char *> g_testName{""};   // the test running now (main), for the stall line
    std::string g_selfPath;                     // this program (selfPath), for the tests that run it as a child

    // this program's own file: what the system says it runs (a program run through PATH has no folder in argv[0], and ChildProcess
    // runs a path as it is), else argv[0] made absolute
    std::string selfPath(const char *argv0)
    {
        std::error_code ec;
#if defined(__APPLE__)
        char buf[4096];
        uint32_t n = sizeof buf;
        if (_NSGetExecutablePath(buf, &n) == 0)
            if (const auto p = std::filesystem::canonical(buf, ec); !ec)
                return p.string();
#elif defined(__linux__)
        if (const auto p = std::filesystem::read_symlink("/proc/self/exe", ec); !ec)
            return p.string();
#endif
        return std::filesystem::absolute(argv0, ec).string();
    }

    // The time this test process could not run: a thread wakes every kTickMs and counts, of each wake more than kLateMs late, the time
    // past that. A stall of a second or more is said with the test it hit (STALL lines), so a flake on a loaded machine shows it
    class StallClock
    {
    public:
        static constexpr int kTickMs = 10, kLateMs = 100, kSayMs = 1000;
        static StallClock &get()
        {
            static StallClock c;
            return c;
        }
        // the stalled time so far, the stall going on now included (the thread may not have woken since), counted as the thread will
        // count it on waking: it never steps back
        int64_t stalledMs() const
        {
            std::lock_guard<std::mutex> lk(mu_);
            return stalledMs_ + stalledPart(nowMs() - lastMs_);
        }
        // the time this process has run (nowMs less the stalled time), both read at one instant
        int64_t runMs() const
        {
            std::lock_guard<std::mutex> lk(mu_);
            const int64_t now = nowMs();
            return now - (stalledMs_ + stalledPart(now - lastMs_));
        }
        // when the last stall ended (nowMs), or 0 with none yet
        int64_t lastStallEndMs() const
        {
            std::lock_guard<std::mutex> lk(mu_);
            return lastStallEndMs_;
        }
        static int64_t nowMs()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        // of a gap between two wakes, the time the process could not run: what is past its tick by more than kLateMs (a lateness up to
        // that is the machine's ordinary scheduling). It grows with the gap from 0, so the run time (runMs) never steps back
        static int64_t stalledPart(int64_t gap) { return gap > kLateMs + kTickMs ? gap - kLateMs - kTickMs : 0; }

    private:
        StallClock()
        {
            lastMs_ = nowMs();
            std::thread([this] {
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(kTickMs));
                    int64_t gap = 0;
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        const int64_t now = nowMs();
                        gap = now - lastMs_;
                        if (stalledPart(gap) > 0)
                            stalledMs_ += stalledPart(gap), lastStallEndMs_ = now;
                        lastMs_ = now;
                    }
                    if (gap >= kSayMs)
                        std::printf("  STALL this process did not run for %lld ms (in %s)\n", static_cast<long long>(gap), g_testName.load());
                }
            }).detach();
        }
        mutable std::mutex mu_;
        int64_t lastMs_ = 0, stalledMs_ = 0, lastStallEndMs_ = 0;   // (mu_) the last wake, the stalled time counted, the last stall's end
    };

    // A deadline `ms` from now that counts only the time this process could run: a stall moves it later by as long (a line the server,
    // stopped with the process, sends on waking, still counts as on time)
    // WOTM_NET_TEST_LIMIT_S: a test still running after limitS seconds of wall time has hung. Its servers' log and
    // "FAILED  <test> (still running after N s: hung; WOTM_NET_TEST_LIMIT_S)" are printed and the run ends with status 3. A wait the
    // machine's load stretched has no end of its own (waitFor counts its sleeps, RunDeadline adds the time the process was stalled); the
    // default (600 s) is far past the slowest test, on a loaded or emulated runner too. The test's name, start and log are read under one
    // lock that main's begin and end take too, so a test that ends as the limit passes is never blamed on the next one, and the thread
    // is joined before main returns
    class TestLimit
    {
    public:
        explicit TestLimit(int limitS) : limitS_(limitS), thread_([this] { watch(); }) {}
        ~TestLimit()
        {
            {
                std::lock_guard<std::mutex> lk(mu_);
                stop_ = true;
            }
            cv_.notify_all();
            thread_.join();
        }
        TestLimit(const TestLimit &) = delete;
        TestLimit &operator=(const TestLimit &) = delete;
        void begin(const char *name)
        {
            std::lock_guard<std::mutex> lk(mu_);
            name_ = name, startMs_ = StallClock::nowMs(), active_ = true;
        }
        void end()
        {
            std::lock_guard<std::mutex> lk(mu_);
            active_ = false;
        }

    private:
        void watch()
        {
            std::unique_lock<std::mutex> lk(mu_);
            while (!stop_)
            {
                cv_.wait_for(lk, std::chrono::milliseconds(200));
                if (stop_ || !active_ || StallClock::nowMs() - startMs_ < int64_t(limitS_) * 1000)
                    continue;
                TestLog::get().print();   // (stdout is unbuffered: nothing is lost to _Exit)
                std::printf("FAILED  %s (still running after %d s: hung; WOTM_NET_TEST_LIMIT_S)\n", name_, limitS_);
                std::_Exit(3);
            }
        }
        const int limitS_;
        std::mutex mu_;
        std::condition_variable cv_;
        bool stop_ = false, active_ = false;
        int64_t startMs_ = 0;
        const char *name_ = "";
        std::thread thread_;   // last: it starts once the rest is made
    };

    class RunDeadline
    {
    public:
        explicit RunDeadline(int ms) : endMs_(StallClock::get().runMs() + ms) {}
        int leftMs() const
        {
            const int64_t left = endMs_ - StallClock::get().runMs();
            return static_cast<int>(std::clamp<int64_t>(left, 0, std::numeric_limits<int>::max()));
        }
        bool passed() const { return leftMs() <= 0; }
        RunDeadline operator+(std::chrono::milliseconds later) const
        {
            RunDeadline d = *this;
            d.endMs_ += later.count();
            return d;
        }

    private:
        int64_t endMs_;   // in the process's run time (StallClock::runMs)
    };

    // MatchClient::waitFrame for up to `ms` of the time this process runs (RunDeadline): a stall of the machine is no frame missing. A
    // wait that fails at once (the match is over) is not tried again
    bool waitFrameRunning(MatchClient &client, uint32_t frame, int ms)
    {
        const RunDeadline until(ms);
        while (!until.passed())
        {
            const int slice = std::min(until.leftMs(), 100);
            const auto asked = std::chrono::steady_clock::now();
            if (client.waitFrame(frame, slice))
                return true;
            if (std::chrono::steady_clock::now() - asked < std::chrono::milliseconds(slice / 2))
                return false;
        }
        return false;
    }

    // MatchClient::waitStarted for up to `ms` of the time this process runs (RunDeadline): a stall of the machine is no start missing.
    // A wait that ends with the client past joining (running, rejected, failed) returns then. `expected`: a start the test needs, so one
    // that does not come prints the client's status and message (a test that expects a refusal passes false). `C`: MatchClient, or a
    // stand-in with its waitStarted, status and message
    template <class C> bool waitStartedRunning(C &client, int ms, bool expected = true)
    {
        const RunDeadline until(ms);
        for (;;)
        {
            if (client.waitStarted(std::min(until.leftMs(), 100)))
                return true;
            const Status st = client.status();   // (it may have started since the slice ran out)
            if (st == Status::Running)
                return true;
            if ((st != Status::Connecting && st != Status::Waiting) || until.passed())
            {
                if (expected)
                    std::printf("  the client did not start: status %d, \"%s\"\n", static_cast<int>(st), client.message().c_str());
                return false;
            }
        }
    }

    // a client that starts running between a slice of the wait running out and its status being read has started (#571: on a slow Windows
    // runner the helper read "match in progress" and said the client did not start)
    TEST(wait_started_running_takes_a_start_between_the_slice_and_the_status)
    {
        struct StartsJustAfterTheSlice
        {
            int slices = 0;
            bool waitStarted(int) { return ++slices, false; }   // the slice runs out while the client still waits
            Status status() const { return slices > 0 ? Status::Running : Status::Waiting; }   // then it runs
            std::string message() const { return "match in progress"; }
        } c;
        CHECK(waitStartedRunning(c, 5000, false));
        CHECK(c.slices == 1);
    }

    // the first line starting with `prefix` within `ms` in all (of the time this process runs: RunDeadline), or "" (a lobby's PINGS
    // every second must not keep a missing line waiting forever)
    std::string readUntil(wotm_net::LineLink &s, const std::string &prefix, int ms = 5000)
    {
        const RunDeadline until(ms);
        std::string line;
        for (int left = ms; left > 0; left = until.leftMs())
        {
            // in slices: a stall of the process inside one runs out that read's own time, not the deadline's. A read that fails at
            // once is a closed link: no line will come
            const int slice = std::min(left, 200);
            const auto asked = std::chrono::steady_clock::now();
            if (!s.readLine(line, slice))
            {
                if (std::chrono::steady_clock::now() - asked < std::chrono::milliseconds(slice / 2))
                    break;
                continue;
            }
            if (line.rfind(prefix, 0) == 0)
                return line;
        }
        return {};
    }

    struct Member
    {
        LineSocket socket;
        std::map<std::string, std::string> match;
    };

    // connects and sends the HELLO for the current protocol (with `extra` words, such as hz=30); returns the WELCOME line
    std::string hello(LineSocket &s, uint16_t port, const std::string &build = "b1", const std::string &extra = "")
    {
        CHECK(s.connect("127.0.0.1", port, 2000));
        s.sendLine("HELLO " + std::to_string(p::kProtocol) + " " + build + (extra.empty() ? "" : " " + extra));
        return readUntil(s, "WELCOME");
    }

    // CREATE <lobby> <name> <monster> [password]: returns the lobby code (empty if the server refused)
    std::string createLobby(LineSocket &s, const std::string &lobby, const std::string &name, int monster, const std::string &password = "")
    {
        s.sendLine("CREATE " + lobby + " " + name + " " + std::to_string(monster) + (password.empty() ? "" : " " + password));
        const std::string created = readUntil(s, "CREATED");
        return created.size() > 8 ? created.substr(8) : std::string{};
    }

    // forms a match through the lobby: the first name creates the lobby (and is the host), the others join by code, and the host
    // picks the stage and the wins (SET) and starts it (START); `hellos`: each member's extra HELLO words
    std::vector<std::unique_ptr<Member>> formMatch(uint16_t port, const std::vector<std::string> &names, const std::vector<int> &monsters,
                                                   int stage = 1, const std::string &build = "b1", int wins = 0,
                                                   const std::vector<std::string> &hellos = {})
    {
        std::vector<std::unique_ptr<Member>> ms;
        std::string code;
        for (size_t i = 0; i < names.size(); ++i)
        {
            ms.push_back(std::make_unique<Member>());
            Member &m = *ms.back();
            CHECK(hello(m.socket, port, build, i < hellos.size() ? hellos[i] : "").rfind("WELCOME", 0) == 0);
            if (i == 0)
            {
                code = createLobby(m.socket, "Lobby", names[i], monsters[i]);
                CHECK(code.size() == 4u);
                continue;
            }
            m.socket.sendLine("JOIN " + code + " " + names[i] + " " + std::to_string(monsters[i]));
            CHECK(readUntil(m.socket, "JOINED") == "JOINED " + code);
        }
        ms[0]->socket.sendLine("SET stage=" + std::to_string(stage) + " wins=" + std::to_string(wins));
        CHECK(readUntil(ms[0]->socket, "SETTINGS " + code + " stage=" + std::to_string(stage)).size() > 0u);
        ms[0]->socket.sendLine("START");
        for (auto &m : ms)
            m->match = p::keyValues(p::words(readUntil(m->socket, "MATCH")));
        return ms;
    }

    ClientConfig clientFor(uint16_t port, const Member &m, const std::string &config = "cfg")
    {
        ClientConfig c;
        c.host = "127.0.0.1";
        c.port = port;
        c.token = m.match.count("token") ? m.match.at("token") : "";
        c.buildId = "b1";
        c.configHash = config;
        c.name = "x";
        c.clock = m.match.count("clock") != 0u && m.match.at("clock") == "1";
        return c;
    }

    // ServerConfig::logSink gets every line the server prints with ServerConfig::log, as printed, whether it prints them or not (the test
    // harness keeps a test's and prints them when it fails)
    TEST(server_log_sink_gets_the_lines_it_would_print)
    {
        std::mutex mu;
        std::vector<std::string> lines;
        ServerConfig cfg = testConfig();
        cfg.log = false;
        cfg.logSink = [&](const std::string &line) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(line);
        };
        Server server(cfg);
        std::string err;
        CHECK(server.start(err));
        std::lock_guard<std::mutex> lk(mu);
        CHECK(std::any_of(lines.begin(), lines.end(), [&](const std::string &l) {
            return l.rfind("[server] listening on port " + std::to_string(cfg.port), 0) == 0;
        }));
    }

    // Wire changes are additive (docs/ONLINE.md "Wire versions"): a client says its wire level in HELLO (wire=<n>, none = 0) and the
    // server sends a member only what that level knows. Level 1 adds the server's own level to WELCOME, the only level 1 field so far;
    // a client without it (an older retained build) gets the WELCOME it always did
    TEST(wire_level_welcome_carries_the_level_only_to_clients_that_know_it)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket old, cur, low;
        CHECK(hello(old, cfg.port) == "WELCOME 0");
        CHECK(hello(cur, cfg.port, "b1", "wire=" + std::to_string(p::kWire)) == "WELCOME 0 wire=" + std::to_string(p::kWire));
        CHECK(hello(low, cfg.port, "b1", "wire=0") == "WELCOME 0");
    }

    // an older retained build (no wire level) and the newest build share a lobby and start a match on the newest server, and no line
    // the older one gets from JOIN to MATCH (its WELCOME: the test above) carries a field of a later level
    TEST(wire_level_an_older_member_joins_a_newer_members_lobby)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket host, old;
        CHECK(hello(host, cfg.port, "b1", "wire=" + std::to_string(p::kWire)).rfind("WELCOME 0", 0) == 0);
        const std::string code = createLobby(host, "Lobby", "Ana", 3);
        CHECK(code.size() == 4u);
        CHECK(hello(old, cfg.port) == "WELCOME 1");
        old.sendLine("JOIN " + code + " Bia 1");
        std::vector<std::string> seen;
        std::string line;
        while (old.readLine(line, 2000))
        {
            seen.push_back(line);
            if (line.rfind("JOINED", 0) == 0)
                break;
        }
        host.sendLine("START");
        while (old.readLine(line, 5000))
        {
            seen.push_back(line);
            if (line.rfind("MATCH ", 0) == 0)
                break;
        }
        CHECK(!seen.empty() && seen.back().rfind("MATCH ", 0) == 0);
        for (const std::string &l : seen)
            CHECK(l.find("wire=") == std::string::npos);
        CHECK(readUntil(host, "MATCH").rfind("MATCH ", 0) == 0);
    }

    // a HELLO's level: absent, or anything that is not a small number, is 0
    TEST(wire_level_of_a_hello)
    {
        CHECK(p::wireOf(p::keyValues(p::words("HELLO 5 b1 hz=30"))) == 0);
        CHECK(p::wireOf(p::keyValues(p::words("HELLO 5 b1 wire=1"))) == 1);
        CHECK(p::wireOf(p::keyValues(p::words("HELLO 5 b1 wire=junk"))) == 0);
        CHECK(p::wireOf(p::keyValues(p::words("HELLO 5 b1 wire=-3"))) == 0);
        CHECK(p::wireOf(p::keyValues(p::words("HELLO 5 b1 wire=99999"))) == 0);
    }

    // whoever creates a lobby is its host: the server hands out a 4-letter code, and the list shows name, host, slots and whether it
    // has a password; the others join by code (upper or lower case); only the host changes the stage and wins (SETTINGS reaches
    // everyone) and starts; the MATCH line carries the code and the wins
    TEST(lobby_create_join_by_code_settings_and_start)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket watcher, a, b;
        CHECK(hello(watcher, cfg.port) == "WELCOME 0");
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "") == "END");

        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby_1", "Ana", 3);
        CHECK(code.size() == 4u);
        CHECK(readUntil(a, "JOINED") == "JOINED " + code);
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=1 wins=0 mods=");
        CHECK(readUntil(a, "MEMBERS") == "MEMBERS " + code + " Ana Ana:3");
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY") == "LOBBY " + code + " waiting 1/8 open Lobby_1 Ana Ana");
        CHECK(readUntil(watcher, "") == "END");

        CHECK(hello(b, cfg.port) == "WELCOME 1");
        std::string lower = code;
        for (char &ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        b.sendLine("JOIN " + lower + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS " + code + " stage=1 wins=0 mods=");
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,") == "MEMBERS " + code + " Ana Ana:3,Bia:1");

        b.sendLine("SET wins=3");
        CHECK(readUntil(b, "ERROR") == "ERROR only the lobby owner can change the stage, wins and modifiers");
        b.sendLine("START");
        CHECK(readUntil(b, "ERROR").find("owner") != std::string::npos);
        a.sendLine("SET stage=5 wins=3 mods=");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=5 wins=3 mods=");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS " + code + " stage=5 wins=3 mods=");
        a.sendLine("SET wins=500");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=5 wins=99 mods=");
        // gameplay modifiers (net/wotm_modifiers.hpp): owner only, any order in, canonical order out; an unknown name changes nothing
        b.sendLine("SET mods=jump");
        CHECK(readUntil(b, "ERROR").find("owner") != std::string::npos);
        a.sendLine("SET mods=turbo,jump");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=5 wins=99 mods=jump,turbo");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS " + code + " stage=5 wins=99 mods=jump,turbo");
        a.sendLine("SET mods=moon stage=2");
        CHECK(readUntil(a, "ERROR").find("unknown modifier") != std::string::npos);
        a.sendLine("SET wins=99");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=5 wins=99 mods=jump,turbo");

        a.sendLine("START");
        const auto ma = p::keyValues(p::words(readUntil(a, "MATCH"))), mb = p::keyValues(p::words(readUntil(b, "MATCH")));
        CHECK(ma.size() > 0u && mb.size() > 0u);
        if (ma.empty() || mb.empty())
            return;
        CHECK(ma.at("lobby") == code && ma.at("players") == "2" && mb.at("players") == "2");
        CHECK(ma.at("stage") == "5" && ma.at("wins") == "99" && mb.at("wins") == "99");
        CHECK(ma.at("monsters") == "3,1" && mb.at("monsters") == "3,1");
        CHECK(ma.at("seed") == mb.at("seed") && ma.at("seed") != "0");
        CHECK(ma.at("step") == "1" && ma.at("names") == "Ana,Bia");
        CHECK(ma.count("mods") && ma.at("mods") == "jump,turbo" && mb.count("mods") && mb.at("mods") == "jump,turbo");
        CHECK(ma.at("you") == "0" && mb.at("you") == "1");
        CHECK(ma.at("token") != mb.at("token") && ma.at("token").size() == 32u);   // unguessable (newToken)

        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY") == "LOBBY " + code + " playing 2/8 open Lobby_1 Ana Ana,Bia");
        LineSocket c;
        hello(c, cfg.port);
        c.sendLine("JOIN " + code + " Cai 2");
        CHECK(readUntil(c, "ERROR").find("match") != std::string::npos);
    }

    // password-protected lobby: shows as locked in the list and only someone sending the right password gets in; an unknown code is
    // refused
    TEST(lobby_password_and_unknown_code)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b, watcher;
        hello(a, cfg.port);
        hello(b, cfg.port);
        hello(watcher, cfg.port);
        const std::string code = createLobby(a, "Friends", "Ana", 3, "pw123");
        CHECK(code.size() == 4u);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY") == "LOBBY " + code + " waiting 1/8 locked Friends Ana Ana");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "ERROR").find("password") != std::string::npos);
        b.sendLine("JOIN " + code + " Bia 1 wrong");
        CHECK(readUntil(b, "ERROR").find("password") != std::string::npos);
        b.sendLine("JOIN " + code + " Bia 1 pw123");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        LineSocket c;
        hello(c, cfg.port);
        c.sendLine(code == "ZZZZ" ? "JOIN YYYY Cai 2" : "JOIN ZZZZ Cai 2");
        CHECK(readUntil(c, "ERROR").find("no such lobby") != std::string::npos);
    }

    // a leaving host (LEAVE or a dropped connection) passes the lobby to the next member; an empty lobby closes and leaves the list
    TEST(lobby_host_passes_on_and_empty_lobby_closes)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket watcher, b;
        hello(watcher, cfg.port);
        std::string code;
        {
            LineSocket a;
            hello(a, cfg.port);
            code = createLobby(a, "Lobby", "Ana", 3);
            hello(b, cfg.port);
            b.sendLine("JOIN " + code + " Bia 1");
            CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        }   // Ana's connection drops
        CHECK(readUntil(b, "MEMBERS " + code + " Bia") == "MEMBERS " + code + " Bia Bia:1");
        b.sendLine("SET wins=2");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS " + code + " stage=1 wins=2 mods=");
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT") == "LEFT " + code);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "") == "END");
    }

    // Quick rematch (roadmap A2): a client that says HELLO ... rejoin=1 gets a TOKEN line when it joins; if its connection drops
    // (a browser page reloads after a match), it stays in the lobby as a ghost for the linger time and comes back with REJOIN
    std::string tokenOf(LineSocket &s)
    {
        const std::string t = readUntil(s, "TOKEN ");
        return t.size() > 6 ? t.substr(6) : std::string{};
    }

    TEST(lobby_rejoin_member_gets_a_token_and_comes_back_after_a_drop)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a;
        hello(a, cfg.port, "b1", "rejoin=1");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(tokenOf(a).size() == 32u);
        std::string tb;
        {
            LineSocket b;
            hello(b, cfg.port, "b1", "rejoin=1");
            b.sendLine("JOIN " + code + " Bia 1");
            tb = tokenOf(b);
            CHECK(tb.size() == 32u);
            CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        }   // Bia's page reloads
        CHECK(readUntil(a, "MEMBERS " + code) == "MEMBERS " + code + " Ana Ana:3");   // a ghost isn't listed
        LineSocket b2;
        hello(b2, cfg.port, "b1", "rejoin=1");
        b2.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(b2, "JOINED") == "JOINED " + code);
        const std::string fresh = tokenOf(b2);
        CHECK(fresh.size() == 32u && fresh != tb);
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        LineSocket b3;   // a token is good once
        hello(b3, cfg.port, "b1", "rejoin=1");
        b3.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(b3, "ERROR").size() > 0u);
        b3.sendLine("REJOIN " + code + " 0123456789abcdef0123456789abcdef");
        CHECK(readUntil(b3, "ERROR").size() > 0u);
    }

    TEST(lobby_owner_who_drops_stays_owner_until_the_ghost_expires)
    {
        ServerConfig cfg = testConfig();
        cfg.lingerMs = 500;
        RunningServer rs(cfg);
        LineSocket b;
        std::string code;
        {
            LineSocket a;
            hello(a, cfg.port, "b1", "rejoin=1");
            code = createLobby(a, "Lobby", "Ana", 3);
            hello(b, cfg.port);
            b.sendLine("JOIN " + code + " Bia 1");
            CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        }   // the owner's page reloads: nobody else takes the lobby yet
        CHECK(readUntil(b, "MEMBERS " + code + " - ") == "MEMBERS " + code + " - Bia:1");
        b.sendLine("START");
        CHECK(readUntil(b, "ERROR").size() > 0u);
        CHECK(readUntil(b, "MEMBERS " + code + " Bia", 3000) == "MEMBERS " + code + " Bia Bia:1");   // the ghost expired: Bia owns it
    }

    TEST(lobby_owner_rejoins_and_owns_the_lobby_again)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket b;
        std::string code, ta;
        {
            LineSocket a;
            hello(a, cfg.port, "b1", "rejoin=1");
            code = createLobby(a, "Lobby", "Ana", 3);
            ta = tokenOf(a);
            hello(b, cfg.port);
            b.sendLine("JOIN " + code + " Bia 1");
            CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        }
        CHECK(readUntil(b, "MEMBERS " + code + " - ") == "MEMBERS " + code + " - Bia:1");
        LineSocket a2;
        hello(a2, cfg.port, "b1", "rejoin=1");
        a2.sendLine("REJOIN " + code + " " + ta);
        CHECK(readUntil(a2, "JOINED") == "JOINED " + code);
        CHECK(readUntil(b, "MEMBERS " + code + " Ana").size() > 0u);
        a2.sendLine("SET wins=3");   // the owner's commands work again
        CHECK(readUntil(a2, "SETTINGS " + code + " stage=1 wins=3") == "SETTINGS " + code + " stage=1 wins=3 mods=");
    }

    // whether lobby `code` is lingering for a rematch (a JOIN says its players are coming back), gone ("no such lobby"), or open
    std::string lobbyState(uint16_t port, const std::string &code)
    {
        LineSocket p;
        hello(p, port);
        p.sendLine("JOIN " + code + " Probe 5");
        const std::string r = readUntil(p, "");
        return r.rfind("ERROR this lobby's players are coming back", 0) == 0 ? "lingering" : r.rfind("ERROR no such lobby", 0) == 0 ? "gone" : r;
    }

    TEST(lobby_left_only_by_ghosts_lingers_then_closes)
    {
        ServerConfig cfg = testConfig();
        cfg.lingerMs = 500;
        RunningServer rs(cfg);
        std::string code;
        {
            LineSocket a;
            hello(a, cfg.port, "b1", "rejoin=1");
            code = createLobby(a, "Lobby", "Ana", 3);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(lobbyState(cfg.port, code) == "lingering");   // still there for the rejoin
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        CHECK(lobbyState(cfg.port, code) == "gone");
    }

    TEST(lobby_rejoin_meets_the_kick_and_the_full_lobby)
    {
        ServerConfig cfg = testConfig();
        cfg.maxPlayers = 2;
        RunningServer rs(cfg);
        LineSocket a;
        hello(a, cfg.port, "b1", "rejoin=1");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        std::string tb, tc;
        {
            LineSocket b;
            hello(b, cfg.port, "b1", "rejoin=1");
            b.sendLine("JOIN " + code + " Bia 1");
            tb = tokenOf(b);
            CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        }
        CHECK(readUntil(a, "MEMBERS " + code) == "MEMBERS " + code + " Ana Ana:3");   // Bia is a ghost now
        a.sendLine("KICK Bia");   // the owner removes the ghost: its token goes with it
        CHECK(readUntil(a, "ERROR", 400).empty());
        LineSocket b2;
        hello(b2, cfg.port, "b1", "rejoin=1");
        b2.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(b2, "ERROR") == "ERROR can't rejoin (that place is gone or was already used); join again with the code");
        {
            LineSocket c;
            hello(c, cfg.port, "b1", "rejoin=1");
            c.sendLine("JOIN " + code + " Caio 2");
            tc = tokenOf(c);
        }
        LineSocket d;
        hello(d, cfg.port);
        d.sendLine("JOIN " + code + " Duda 5");   // Caio's ghost holds a seat: a stranger can't take it during the rematch window
        CHECK(readUntil(d, "ERROR") == "ERROR lobby is full");
        LineSocket c2;
        hello(c2, cfg.port, "b1", "rejoin=1");
        c2.sendLine("REJOIN " + code + " " + tc);   // and Caio gets back in
        CHECK(readUntil(c2, "JOINED") == "JOINED " + code);
    }

    TEST(lobby_no_ghost_after_leave_or_without_rejoin)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        hello(a, cfg.port, "b1", "rejoin=1");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        hello(b, cfg.port);
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        CHECK(readUntil(b, "TOKEN", 300).empty());   // no rejoin=1, no token
        hello(c, cfg.port, "b1", "rejoin=1");
        c.sendLine("JOIN " + code + " Caio 2");
        const std::string tc = tokenOf(c);
        c.sendLine("LEAVE");
        CHECK(readUntil(c, "LEFT") == "LEFT " + code);
        c.sendLine("REJOIN " + code + " " + tc);   // leaving on purpose gives the token up
        CHECK(readUntil(c, "ERROR").size() > 0u);
    }

    TEST(lobby_lingering_lobbies_are_capped)
    {
        ServerConfig cfg = testConfig();
        cfg.maxLingering = 1;
        RunningServer rs(cfg);
        std::vector<std::string> codes;
        for (const char *name : {"Ana", "Bia"})
        {
            LineSocket s;
            hello(s, cfg.port, "b1", "rejoin=1");
            codes.push_back(createLobby(s, std::string("L") + name, name, 3));
        }   // both owners drop: the first lobby lingers, the second is over the cap and closes
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(lobbyState(cfg.port, codes[0]) == "lingering");
        CHECK(lobbyState(cfg.port, codes[1]) == "gone");
    }

    // a member already in the lobby can't REJOIN it with someone else's token: that would erase the ghost, empty and close the
    // lobby under the member, then add them to a closed slot
    TEST(lobby_rejoin_into_ones_own_lobby_is_refused)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, watcher;
        hello(watcher, cfg.port);
        hello(a, cfg.port, "b1", "rejoin=1");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        std::string tb;
        {
            LineSocket b;
            hello(b, cfg.port, "b1", "rejoin=1");
            b.sendLine("JOIN " + code + " Bia 1");
            tb = tokenOf(b);
            CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        }
        CHECK(readUntil(a, "MEMBERS " + code) == "MEMBERS " + code + " Ana Ana:3");
        a.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(a, "ERROR").size() > 0u);
        a.sendLine("SET wins=4");   // still the owner of the same, open lobby
        CHECK(readUntil(a, "SETTINGS " + code + " stage=1 wins=4").size() > 0u);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY " + code).size() > 0u);
    }

    // staggered rematch exit: an early REJOIN while the other player's match socket is still open fails with "lobby is in a match"
    // without consuming the ghost or token, so retrying once the match closes restores both players and the owner
    TEST(lobby_rejoin_succeeds_after_match_ends_even_after_an_early_attempt)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        std::string code, ta, tb;
        MatchClient ca, cb;
        {
            LineSocket a, b;
            hello(a, cfg.port, "b1", "rejoin=1");
            code = createLobby(a, "Lobby", "Ana", 3);
            ta = tokenOf(a);
            CHECK(ta.size() == 32u);
            hello(b, cfg.port, "b1", "rejoin=1");
            b.sendLine("JOIN " + code + " Bia 1");
            tb = tokenOf(b);
            CHECK(tb.size() == 32u);
            CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
            a.sendLine("START");
            const auto ma = p::keyValues(p::words(readUntil(a, "MATCH")));
            const auto mb = p::keyValues(p::words(readUntil(b, "MATCH")));
            ClientConfig cfa, cfb;
            cfa.host = cfb.host = "127.0.0.1";
            cfa.port = cfb.port = cfg.port;
            cfa.token = ma.at("token");
            cfb.token = mb.at("token");
            cfa.buildId = cfb.buildId = "b1";
            cfa.configHash = cfb.configHash = "cfg";
            cfa.name = "Ana";
            cfb.name = "Bia";
            std::string err;
            CHECK(ca.start(cfa, err) && cb.start(cfb, err));
            CHECK(waitStartedRunning(ca, 5000) && waitStartedRunning(cb, 5000));
            // Ana reloads while Bia is still in the match
            ca.stop();
        }
        LineSocket a2;
        hello(a2, cfg.port, "b1", "rejoin=1");
        a2.sendLine("REJOIN " + code + " " + ta);
        CHECK(readUntil(a2, "ERROR") == "ERROR lobby is in a match; wait for it to end");
        // Bia leaves the match too: the match ends and Ana's retry with the same token succeeds
        cb.stop();
        bool rejoined = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline)
        {
            a2.sendLine("REJOIN " + code + " " + ta);
            const std::string r = readUntil(a2, "");
            if (r == "JOINED " + code)
            {
                rejoined = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(rejoined);
        const std::string fresh = tokenOf(a2);
        CHECK(fresh.size() == 32u && fresh != ta);
        LineSocket b2;
        hello(b2, cfg.port, "b1", "rejoin=1");
        b2.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(b2, "JOINED") == "JOINED " + code);
        CHECK(readUntil(a2, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        a2.sendLine("SET wins=3");   // owner status survived the early REJOIN refusal
        CHECK(readUntil(a2, "SETTINGS " + code + " stage=1 wins=3").size() > 0u);
    }

    // the linger cap holds also for a lobby that already has ghosts when its last member drops or leaves
    TEST(lobby_linger_cap_counts_lobbies_that_already_have_ghosts)
    {
        ServerConfig cfg = testConfig();
        cfg.maxLingering = 1;
        RunningServer rs(cfg);
        std::string first;
        {
            LineSocket a;
            hello(a, cfg.port, "b1", "rejoin=1");
            first = createLobby(a, "First", "Ana", 3);
        }   // the first lobby lingers: the cap is reached
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        std::vector<std::string> codes;
        for (const bool drop : {true, false})
        {
            LineSocket c;
            hello(c, cfg.port, "b1", "rejoin=1");
            const std::string code = createLobby(c, drop ? "Drop" : "Leave", "Caio", 2);
            codes.push_back(code);
            {
                LineSocket d;
                hello(d, cfg.port, "b1", "rejoin=1");
                d.sendLine("JOIN " + code + " Duda 1");
                CHECK(tokenOf(d).size() == 32u);
                CHECK(readUntil(c, "MEMBERS " + code + " Caio Caio:2,Duda:1").size() > 0u);
            }   // Duda is a ghost of this lobby
            CHECK(readUntil(c, "MEMBERS " + code) == "MEMBERS " + code + " Caio Caio:2");
            if (!drop)
            {
                c.sendLine("LEAVE");
                CHECK(readUntil(c, "LEFT") == "LEFT " + code);
            }
        }   // the last live member goes: over the cap, so these lobbies close instead of lingering
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(lobbyState(cfg.port, first) == "lingering");
        CHECK(lobbyState(cfg.port, codes[0]) == "gone");
        CHECK(lobbyState(cfg.port, codes[1]) == "gone");
    }

    // a reload whose old socket the server hasn't noticed dropping yet (a phone switching networks): REJOIN with the token the live
    // connection holds takes that place over
    TEST(lobby_rejoin_takes_over_a_place_whose_old_connection_lingers)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b, b2;
        hello(a, cfg.port, "b1", "rejoin=1");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        hello(b, cfg.port, "b1", "rejoin=1");
        b.sendLine("JOIN " + code + " Bia 1");
        const std::string tb = tokenOf(b);
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        hello(b2, cfg.port, "b1", "rejoin=1");   // b is still connected
        b2.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(b2, "JOINED") == "JOINED " + code);
        CHECK(tokenOf(b2).size() == 32u);
        b.sendLine("SET wins=2");   // the old connection is out of the lobby
        CHECK(readUntil(b, "ERROR").size() > 0u);
    }

    // a ghost keeps its name; a lobby left with only ghosts takes no newcomer and isn't listed (its players are coming back)
    TEST(lobby_ghosts_keep_their_name_and_a_ghost_only_lobby_is_rejoin_only)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, watcher, c;
        hello(watcher, cfg.port);
        hello(a, cfg.port, "b1", "rejoin=1");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        std::string tb;
        {
            LineSocket b;
            hello(b, cfg.port, "b1", "rejoin=1");
            b.sendLine("JOIN " + code + " Bia 1");
            tb = tokenOf(b);
            CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        }
        CHECK(readUntil(a, "MEMBERS " + code) == "MEMBERS " + code + " Ana Ana:3");
        hello(c, cfg.port);
        c.sendLine("JOIN " + code + " Bia 2");
        CHECK(readUntil(c, "ERROR") == "ERROR name already taken in the lobby");
        a.sendLine("LEAVE");   // only Bia's ghost is left
        CHECK(readUntil(a, "LEFT") == "LEFT " + code);
        c.sendLine("JOIN " + code + " Caio 2");
        CHECK(readUntil(c, "ERROR").rfind("ERROR this lobby's players are coming back", 0) == 0);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "") == "END");
        LineSocket b2;
        hello(b2, cfg.port, "b1", "rejoin=1");
        b2.sendLine("REJOIN " + code + " " + tb);
        CHECK(readUntil(b2, "JOINED") == "JOINED " + code);
        CHECK(readUntil(b2, "MEMBERS " + code + " Bia") == "MEMBERS " + code + " Bia Bia:1");   // and it owns the lobby now
    }

    // a watcher left in a lobby whose players are coming back does not open it: still rejoin-only, still not listed
    TEST(lobby_left_to_ghosts_and_a_watcher_is_still_rejoin_only)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, w, lister, c;
        hello(lister, cfg.port);
        hello(a, cfg.port, "b1", "rejoin=1 wire=" + std::to_string(p::kWire));
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        {
            LineSocket b;
            hello(b, cfg.port, "b1", "rejoin=1");
            b.sendLine("JOIN " + code + " Bia 1");
            tokenOf(b);
            CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1").size() > 0u);
        }
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(w, "") == "JOINED " + code);
        a.sendLine("LEAVE");   // Bia's ghost and the watcher are left
        CHECK(readUntil(a, "LEFT") == "LEFT " + code);
        hello(c, cfg.port);
        c.sendLine("JOIN " + code + " Caio 2");
        CHECK(readUntil(c, "ERROR").rfind("ERROR this lobby's players are coming back", 0) == 0);
        lister.sendLine("LIST");
        CHECK(readUntil(lister, "") == "END");
    }

    // members stay in the lobby during the match; once everyone leaves the match (QUIT closes the game), the lobby goes back to
    // waiting with the same members and the host can start another one
    TEST(lobby_members_stay_through_a_match_and_start_again)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1}, 2, "b1", 3);
        {
            MatchClient a, b;
            std::string err;
            CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
            CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
            a.stop();
            b.stop();
        }
        const std::string code = ms[0]->match.count("lobby") ? ms[0]->match.at("lobby") : "";
        CHECK(readUntil(ms[0]->socket, "MEMBERS " + code, 5000) == "MEMBERS " + code + " Ana Ana:3,Bia:1");
        LineSocket watcher;
        hello(watcher, cfg.port);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY") == "LOBBY " + code + " waiting 2/8 open Lobby Ana Ana,Bia");
        ms[0]->socket.sendLine("START");
        const auto again = p::keyValues(p::words(readUntil(ms[1]->socket, "MATCH")));
        CHECK(again.count("wins") && again.at("wins") == "3" && again.at("stage") == "2");
        CHECK(again.count("token") && ms[1]->match.count("token") && again.at("token") != ms[1]->match.at("token"));
    }

    TEST(lobby_refuses_other_protocols_builds_and_full_lobbies)
    {
        ServerConfig cfg = testConfig();
        cfg.maxPlayers = 2;
        cfg.lobbies = 1;
        RunningServer rs(cfg);
        LineSocket old;
        CHECK(old.connect("127.0.0.1", cfg.port, 2000));
        old.sendLine("HELLO 2 b1");   // protocol 2: pad states without mouse motion
        CHECK(readUntil(old, "ERROR").find("protocol") != std::string::npos);

        LineSocket a, b, c, d;
        hello(a, cfg.port);
        hello(b, cfg.port, "b2");
        hello(c, cfg.port);
        hello(d, cfg.port);
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        b.sendLine("JOIN " + code + " Bia 2");
        CHECK(readUntil(b, "ERROR").find("build") != std::string::npos);
        c.sendLine("JOIN " + code + " Cai 2");
        CHECK(readUntil(c, "JOINED") == "JOINED " + code);
        d.sendLine("JOIN " + code + " Dan 2");
        CHECK(readUntil(d, "ERROR").find("full") != std::string::npos);
        d.sendLine("CREATE Other Dan 2");
        CHECK(readUntil(d, "ERROR").find("lobbies") != std::string::npos);   // the server only has 1 lobby
    }

    // a monster with no file on the disc (spider 6, ogre 12, outside the table) or with no free costume (jelly has only 1) can't join
    // (or create a lobby): the game's load would hang on every PC
    TEST(lobby_refuses_monsters_the_disc_does_not_have)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        hello(a, cfg.port);
        hello(b, cfg.port);
        for (const char *bad : {"6", "12", "0", "16"})
        {
            a.sendLine(std::string("CREATE Lobby Ana ") + bad);
            CHECK(readUntil(a, "ERROR").find("monster") != std::string::npos);
        }
        const std::string code = createLobby(a, "Lobby", "Ana", 14);
        CHECK(code.size() == 4u);
        for (const char *bad : {"6", "12"})
        {
            b.sendLine("JOIN " + code + " Bia " + bad);
            CHECK(readUntil(b, "ERROR").find("monster") != std::string::npos);
        }
        b.sendLine("JOIN " + code + " Bia 14");
        CHECK(readUntil(b, "ERROR").find("costume") != std::string::npos);
        b.sendLine("JOIN " + code + " Bia 3");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
    }

    // costumes handed out the way userintMainDirect does: requested ones first, then the lowest free one (Goliath, 13, starts at 1:
    // costume 0 is a prototype)
    TEST(monster_list_fits_with_the_game_costume_rule)
    {
        int bad = -1;
        const int goliaths[] = {13, 13};
        CHECK(wotm_monsters::fits(goliaths, nullptr, 1));
        CHECK(!wotm_monsters::fits(goliaths, nullptr, 2, &bad));
        CHECK(bad == 1);
        const int goliathProto[] = {0, -1};
        CHECK(wotm_monsters::fits(goliaths, goliathProto, 2));   // the requested prototype plus the automatic 1
        const int jellies[] = {14, 14};
        CHECK(!wotm_monsters::fits(jellies, nullptr, 2));
        const int monkeys[] = {1, 1, 1, 1, 1};
        CHECK(wotm_monsters::fits(monkeys, nullptr, 5));   // the fifth repeats costume 0
        const int asked[] = {3, -1, -1};
        const int lizards[] = {3, 3, 3};
        CHECK(wotm_monsters::fits(lizards, asked, 3));   // 3 requested, the others get 0 and 1
        const int missing[] = {1, -1};
        const int jellyAsked[] = {14, 14};
        CHECK(!wotm_monsters::fits(jellyAsked, missing, 2, &bad));   // jelly only has costume 0
        CHECK(bad == 0);
        const int spider[] = {6};
        CHECK(!wotm_monsters::fits(spider, nullptr, 1));
    }

    // The game wraps costumes (the fifth of a species repeats costume 0), but every Preytor brings its homing bugs from one pool of 12 (three each): five of
    // a species overflow it into other globals. A lobby takes at most four of a species, a created skin included
    TEST(lobby_takes_at_most_four_of_one_monster)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c, d, e, f;
        hello(a, cfg.port);
        const std::string code = createLobby(a, "Lobby", "Ana", 5);
        CHECK(code.size() == 4u);
        LineSocket *others[3] = {&b, &c, &d};
        const char *names[3] = {"Bia", "Cy", "Di"};
        for (int i = 0; i < 3; ++i)
        {
            hello(*others[i], cfg.port);
            others[i]->sendLine("JOIN " + code + " " + names[i] + " 5");
            CHECK(readUntil(*others[i], "JOINED") == "JOINED " + code);   // four Preytors
        }
        hello(e, cfg.port);
        e.sendLine("JOIN " + code + " Edu 5");
        CHECK(readUntil(e, "ERROR") == "ERROR that monster is full in the lobby (4 max), pick another");
        e.sendLine("JOIN " + code + " Edu 5:myskin");
        CHECK(readUntil(e, "ERROR") == "ERROR that monster is full in the lobby (4 max), pick another");   // a skin of it counts too
        e.sendLine("JOIN " + code + " Edu 3");
        CHECK(readUntil(e, "JOINED") == "JOINED " + code);
        e.sendLine("MONSTER 5");   // changing to a full monster is refused as well
        CHECK(readUntil(e, "ERROR") == "ERROR that monster is full in the lobby (4 max), pick another");
        hello(f, cfg.port);
        f.sendLine("JOIN " + code + " Fay 3");
        CHECK(readUntil(f, "JOINED") == "JOINED " + code);   // other species still fill up the lobby
        // the first MEMBERS line that shows `who` (earlier ones are in the socket's buffer)
        auto membersWith = [](LineSocket &s, const std::string &who) {
            for (int i = 0; i < 12; ++i)
            {
                const std::string line = readUntil(s, "MEMBERS");
                if (line.find(who) != std::string::npos)
                    return true;
            }
            return false;
        };
        b.sendLine("MONSTER 7");   // a Preytor leaves the group of four...
        CHECK(membersWith(b, "Bia:7"));
        e.sendLine("MONSTER 5");   // ...and a place is free again
        CHECK(membersWith(e, "Edu:5"));
    }

    TEST(lobby_refuses_a_second_goliath)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        hello(a, cfg.port);
        hello(b, cfg.port);
        const std::string code = createLobby(a, "Lobby", "Ana", 13);
        CHECK(code.size() == 4u);
        b.sendLine("JOIN " + code + " Bia 13");
        CHECK(readUntil(b, "ERROR").find("costume") != std::string::npos);
    }

    // MONSTER <monster>: a member changes monster while the lobby waits (#14); everyone gets the new MEMBERS line and the match uses it.
    // Same checks as JOIN, against the other members only; refused outside a lobby and while its match runs
    TEST(lobby_member_changes_monster_before_the_match)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        hello(a, cfg.port);
        hello(b, cfg.port);
        hello(c, cfg.port);
        c.sendLine("MONSTER 3");
        CHECK(readUntil(c, "ERROR") == "ERROR join a lobby first");
        const std::string code = createLobby(a, "Lobby", "Ana", 14);
        CHECK(code.size() == 4u);
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:14,") == "MEMBERS " + code + " Ana Ana:14,Bia:1");

        b.sendLine("MONSTER 5");
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:14,Bia:5") == "MEMBERS " + code + " Ana Ana:14,Bia:5");
        CHECK(readUntil(b, "MEMBERS " + code + " Ana Ana:14,Bia:5") == "MEMBERS " + code + " Ana Ana:14,Bia:5");
        b.sendLine("MONSTER 6");
        CHECK(readUntil(b, "ERROR").find("monster") != std::string::npos);
        b.sendLine("MONSTER 14");   // the jelly has one costume and Ana has it
        CHECK(readUntil(b, "ERROR").find("costume") != std::string::npos);
        a.sendLine("MONSTER 14");   // keeping your own monster is not a clash with yourself
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:14,Bia:5") == "MEMBERS " + code + " Ana Ana:14,Bia:5");

        a.sendLine("START");
        const auto match = p::keyValues(p::words(readUntil(b, "MATCH")));
        CHECK(match.count("monsters") && match.at("monsters") == "14,5");
        b.sendLine("MONSTER 3");
        CHECK(readUntil(b, "ERROR").find("match") != std::string::npos);
    }

    // creations online (protocol 5): the stage can be a saved map's id and a member's monster can carry a skin id
    // ("<monster>:<skin>"); both go into the MATCH line as WOTM_MATCH reads them. Every PC needs the same mods (the config hash)
    TEST(lobby_carries_map_ids_and_skins)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        hello(a, cfg.port);
        hello(b, cfg.port);
        a.sendLine("CREATE Lobby Ana 3:green");
        const std::string created = readUntil(a, "CREATED");
        const std::string code = created.size() > 8 ? created.substr(8) : std::string{};
        CHECK(code.size() == 4u);
        CHECK(readUntil(a, "MEMBERS") == "MEMBERS " + code + " Ana Ana:3:green");
        b.sendLine("JOIN " + code + " Bia 3:Bad!");   // a skin id is a-z, 0-9 and _ (up to 32), as the game scans them
        CHECK(readUntil(b, "ERROR").find("skin") != std::string::npos);
        b.sendLine("JOIN " + code + " Bia 3:2");   // a leading digit is a disc costume number to WOTM_MATCH, which skips the costume check
        CHECK(readUntil(b, "ERROR").find("skin") != std::string::npos);
        b.sendLine("JOIN " + code + " Bia 3:green");   // the same skin twice: the game would give the second a disc costume
        CHECK(readUntil(b, "ERROR").find("skin") != std::string::npos);
        b.sendLine("JOIN " + code + " Bia 3");   // the same monster with its disc costume is fine
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        b.sendLine("MONSTER 1:blue");
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3:green,Bia:1") == "MEMBERS " + code + " Ana Ana:3:green,Bia:1:blue");

        a.sendLine("SET stage=t1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=t1 wins=0 mods=");
        a.sendLine("SET stage=9lives");   // a map id starts with a letter, then a-z, 0-9 and _ (up to 16)
        CHECK(readUntil(a, "ERROR").find("stage") != std::string::npos);
        a.sendLine("SET stage=Big-Map");
        CHECK(readUntil(a, "ERROR").find("stage") != std::string::npos);
        a.sendLine("SET wins=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=t1 wins=1 mods=");

        a.sendLine("START");
        const auto ma = p::keyValues(p::words(readUntil(a, "MATCH"))), mb = p::keyValues(p::words(readUntil(b, "MATCH")));
        CHECK(ma.count("stage") && ma.at("stage") == "t1" && mb.count("stage") && mb.at("stage") == "t1");
        CHECK(ma.count("monsters") && ma.at("monsters") == "3:green,1:blue");
        a.sendLine("SET stage=4");   // back to a stock stage by number
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS " + code + " stage=4 wins=1 mods=");
    }

    // the lobby client the game and wotm_lobby use (as tools/net_lobby.py): the owner creates, sets the stage and wins, waits for the
    // second player and starts; the other joins by code; both get the MATCH and its game environment
    TEST(lobby_client_creates_joins_and_gets_the_match_environment)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LobbyClient a, b;
        std::string err;
        CHECK(a.connect("127.0.0.1", cfg.port, "b1", err));
        const std::string code = a.create("Sala", "Ana", "3:green", "", err);
        CHECK(code.size() == 4u);
        CHECK(a.set("t1", 2, "turbo", err));
        CHECK(b.connect("127.0.0.1", cfg.port, "b1", err));
        CHECK(b.join(code, "Bia", "1", "", err));
        CHECK(a.waitMembers(2, err, 5000));
        CHECK(a.start(err));
        std::map<std::string, std::string> ma, mb;
        CHECK(a.waitMatch(ma, err, 5000) && b.waitMatch(mb, err, 5000));
        const auto env = matchEnv(mb, "127.0.0.1");
        std::map<std::string, std::string> e(env.begin(), env.end());
        CHECK(e["WOTM_NET"] == "127.0.0.1:" + std::to_string(cfg.port));
        CHECK(e["WOTM_MATCH"] == "3:green,1,t1");
        CHECK(e["WOTM_PLAYERS"] == "2" && e["WOTM_LOCALPLAYER"] == "2" && e["WOTM_NETNAME"] == "Bia");
        CHECK(e["WOTM_KILLTARGET"] == "2" && e["WOTM_MODIFIERS"] == "turbo");
        CHECK(!e["WOTM_NETTOKEN"].empty() && e["WOTM_NETTOKEN"] != matchEnv(ma, "127.0.0.1")[1].second);

        LobbyClient c;
        CHECK(c.connect("127.0.0.1", cfg.port, "b1", err));
        CHECK(!c.join("QQQQ", "Cid", "1", "", err) && err.find("no such lobby") != std::string::npos);
        LobbyClient old;
        CHECK(!old.connect("127.0.0.1", cfg.port, "b1", err, p::kProtocol - 1) && err.find("protocol") != std::string::npos);
    }

    // two match clients exchange frames of input and see the same timeline; each frame is checked as soon as it is ready, because
    // waitFrame keeps only the last 256 frames
    void exchange(MatchClient &a, MatchClient &b, uint32_t frames)
    {
        const uint32_t d = a.delay();
        for (uint32_t f = 0; f < frames; ++f)
        {
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            b.pushLocal(f + d, pressed(static_cast<uint16_t>(0x8000u | f)));
        }
        bool all = true, same = true, right = true;
        for (uint32_t f = 0; f < frames + d && all; ++f)
        {
            all = waitFrameRunning(a, f, 3000) && waitFrameRunning(b, f, 3000);
            for (int pl = 0; pl < 2 && all; ++pl)
            {
                same = same && a.input(pl, f) == b.input(pl, f);
                const PadState want = f < d ? PadState{} : pressed(static_cast<uint16_t>((pl ? 0x8000u : 0u) | (f - d)));
                right = right && a.input(pl, f) == want;
            }
        }
        CHECK(all);
        CHECK(same);
        CHECK(right);
    }

    // ---- master server (the list of public servers) ----

    using wotm_net::Master;
    using wotm_net::MasterConfig;

    struct RunningMaster
    {
        Master master;
        std::atomic<bool> stop{false};
        std::thread thread;
        explicit RunningMaster(MasterConfig c) : master(quiet(c))
        {
            std::string err;
            if (!master.start(err))
                std::printf("  master failed to start: %s\n", err.c_str());
            thread = std::thread([this] {
                while (!stop)
                    master.poll(1);
            });
        }
        ~RunningMaster()
        {
            stop = true;
            thread.join();
        }
        static MasterConfig quiet(MasterConfig c)
        {
            c.log = std::getenv("WOTM_NET_TEST_LOG") != nullptr;
            return c;
        }
    };

    // SERVERS: the SERVER lines up to END
    std::vector<std::string> serverRows(uint16_t masterPort)
    {
        LineSocket s;
        std::vector<std::string> rows;
        if (!s.connect("127.0.0.1", masterPort, 2000))
            return rows;
        s.sendLine("SERVERS");
        std::string line;
        while (s.readLine(line, 2000) && line != "END")
            if (line.rfind("SERVER ", 0) == 0)
                rows.push_back(line);
        return rows;
    }

    // waits up to 3 s for the master's list to be exactly `want`
    bool listBecomes(uint16_t masterPort, const std::vector<std::string> &want)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < until)
        {
            if (serverRows(masterPort) == want)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return false;
    }

    std::string masterReply(uint16_t masterPort, const std::string &line)
    {
        LineSocket s;
        std::string reply;
        if (s.connect("127.0.0.1", masterPort, 2000) && s.sendLine(line))
            s.readLine(reply, 2000);
        return reply;
    }

    // a server started with announce settings appears in the master's list under the address the master saw, with its port, name and
    // lobby counts (open lobbies, how many of them are waiting for players, players in lobbies), and the counts follow the server
    TEST(master_lists_announcing_servers_with_their_lobby_counts)
    {
        MasterConfig mc;
        mc.port = freePort();
        RunningMaster master(mc);
        ServerConfig sc = testConfig();
        sc.announceHost = "127.0.0.1";
        sc.announcePort = mc.port;
        sc.name = "LanesPC";
        sc.announceEveryMs = 50;
        RunningServer server(sc);
        const std::string row = "SERVER 127.0.0.1 " + std::to_string(sc.port) + " " + std::to_string(p::kProtocol) + " ";
        CHECK(listBecomes(mc.port, {row + "0 0 0 16 LanesPC"}));

        LineSocket ana, bia;
        hello(ana, sc.port);
        const std::string code = createLobby(ana, "Fun", "Ana", 3);
        CHECK(listBecomes(mc.port, {row + "1 1 1 16 LanesPC"}));
        hello(bia, sc.port);
        bia.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(bia, "JOINED") == "JOINED " + code);
        CHECK(listBecomes(mc.port, {row + "1 1 2 16 LanesPC"}));
        ana.close();
        bia.close();
        CHECK(listBecomes(mc.port, {row + "0 0 0 16 LanesPC"}));
    }

    // a server that stops announcing (closed, crashed, offline) leaves the list once its last announce is older than expireMs; one that
    // announces again comes back; two servers on the same address are told apart by their port
    TEST(master_forgets_servers_that_stop_announcing)
    {
        MasterConfig mc;
        mc.port = freePort();
        mc.expireMs = 300;
        RunningMaster master(mc);
        const std::string proto = std::to_string(p::kProtocol);
        CHECK(masterReply(mc.port, "ANNOUNCE " + proto + " 7777 2 1 3 16 Alpha") == "OK");
        CHECK(masterReply(mc.port, "ANNOUNCE " + proto + " 7790 0 0 0 4 Beta") == "OK");
        CHECK(listBecomes(mc.port, {"SERVER 127.0.0.1 7777 " + proto + " 2 1 3 16 Alpha", "SERVER 127.0.0.1 7790 " + proto + " 0 0 0 4 Beta"}));
        CHECK(listBecomes(mc.port, {}));
        CHECK(masterReply(mc.port, "ANNOUNCE " + proto + " 7777 1 0 2 16 Alpha") == "OK");
        CHECK(listBecomes(mc.port, {"SERVER 127.0.0.1 7777 " + proto + " 1 0 2 16 Alpha"}));
    }

    // malformed announces are refused and listed nowhere; servers of another protocol are listed with it (so a client can show them as
    // needing another version) instead of disappearing
    TEST(master_refuses_malformed_announces)
    {
        MasterConfig mc;
        mc.port = freePort();
        RunningMaster master(mc);
        CHECK(masterReply(mc.port, "ANNOUNCE 2 7777 1 1").rfind("ERROR", 0) == 0);
        CHECK(masterReply(mc.port, "ANNOUNCE 2 notaport 1 1 1 16 X").rfind("ERROR", 0) == 0);
        CHECK(masterReply(mc.port, "ANNOUNCE 2 7777 1 1 1 16 bad!name").rfind("ERROR", 0) == 0);
        CHECK(masterReply(mc.port, "HELLO").rfind("ERROR", 0) == 0);
        CHECK(masterReply(mc.port, "ANNOUNCE 9 7777 0 0 0 16 Future") == "OK");
        CHECK(listBecomes(mc.port, {"SERVER 127.0.0.1 7777 9 0 0 0 16 Future"}));
    }

    TEST(match_clients_share_every_frame_of_input)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err));
        CHECK(b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        CHECK(a.localPlayer() == 0 && b.localPlayer() == 1 && a.players() == 2);
        CHECK(a.delay() >= 1u && a.delay() == b.delay());
        CHECK(a.names() == std::vector<std::string>({"Ana", "Bia"}));
        exchange(a, b, 100);
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // what the server queues for ENet in a poll (the relays: tickMatches) goes out in that poll, not after the next one's wait: with
    // Bia's inputs all in, each of Ana's is the only packet on its way, and its relay would otherwise wait for Ana's resend (16 ms)
    TEST(match_relays_go_out_without_waiting_out_the_poll)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg, 200);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err));
        CHECK(b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t d = a.delay(), steps = 11;
        for (uint32_t f = 0; f < steps; ++f)
            b.pushLocal(f + d, PadState{});
        std::vector<double> took;
        bool all = true;
        for (uint32_t f = 0; f < steps && all; ++f)
        {
            const auto t0 = std::chrono::steady_clock::now();
            a.pushLocal(f + d, PadState{});
            all = waitFrameRunning(b, f + d, 3000);
            took.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        CHECK(all);
        std::sort(took.begin(), took.end());
        const double median = took.empty() ? 0.0 : took[took.size() / 2];
        CHECK(median < 8.0);
        if (median >= 8.0)
            std::printf("  median relay took %.1f ms\n", median);
    }

    // up to 8 players (4 in the game's player slots and 4 in AI slots driven by the network): lobby, 30 Hz and everyone's inputs
    TEST(match_with_eight_players_shares_every_input)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        const std::vector<std::string> names = {"P1", "P2", "P3", "P4", "P5", "P6", "P7", "P8"};
        auto ms = formMatch(cfg.port, names, {3, 1, 2, 5, 4, 7, 8, 9});
        CHECK(ms[7]->match.count("players") && ms[7]->match.at("players") == "8" && ms[7]->match.at("step") == "2");
        if (!ms[7]->match.count("you"))
            return;   // the eighth didn't get into the match: the rest can't run
        CHECK(ms[7]->match.at("you") == "7");
        std::vector<std::unique_ptr<MatchClient>> cs;
        std::string err;
        for (auto &m : ms)
        {
            cs.push_back(std::make_unique<MatchClient>());
            CHECK(cs.back()->start(clientFor(cfg.port, *m), err));
        }
        bool started = true;
        for (auto &c : cs)
            started = started && waitStartedRunning(*c, 5000);
        CHECK(started);
        const uint32_t d = cs[0]->delay();
        for (uint32_t f = 0; f < 60; ++f)
            for (int p = 0; p < 8; ++p)
                cs[static_cast<size_t>(p)]->pushLocal(f + d, pressed(static_cast<uint16_t>((p << 8) | f)));
        bool all = true, same = true;
        for (auto &c : cs)
            all = all && waitFrameRunning(*c, d + 59, 5000);
        CHECK(all);
        for (uint32_t f = d; f < d + 60; ++f)
            for (int p = 0; p < 8; ++p)
                for (auto &c : cs)
                    same = same && c->input(p, f) == pressed(static_cast<uint16_t>((p << 8) | (f - d)));
        CHECK(same);
    }

    // The server re-picks each player's delay from the round trips while the match runs and the clients follow it one frame at a time;
    // every frame still has exactly one input per player, the same on both PCs
    // pushSample says which frame the sample fills (the input latency probe starts from it, wotm_latency.hpp)
    TEST(match_sample_names_the_frame_it_fills)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t d = a.delay();
        CHECK(a.pushSample(pressed(0x4000)) == d);
        CHECK(a.pushSample(pressed(0x4000)) == d + 1u);
        MatchClient idle;
        CHECK(idle.pushSample(pressed(0x4000)) == MatchClient::kNoFrame);   // not in a match
    }

    // pushSample also says every frame its sample filled and with what, through a delay rise (a repeat of the sample before, its mouse
    // off) and a fall (a skipped sample's mouse carried into the next): what a thin player keeps of its own inputs (wotm_overrides.cpp)
    TEST(match_sample_names_every_frame_it_fills_through_delay_steps)
    {
        ServerConfig cfg = testConfig();
        cfg.paceMs = 20;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        std::map<uint32_t, PadState> filled;   // what a's samples filled, by frame
        uint32_t i = 0, next = a.delay(), repeats = 0, skips = 0;
        int64_t mouseIn = 0, mouseFilled = 0;
        bool ok = true, inOrder = true, lastIsReturned = true;
        const auto run = [&](uint32_t samples) {
            for (const uint32_t end = i + samples; i < end && ok; ++i)
            {
                PadState s = pressed(0x10);   // steady buttons, so the delay can step; the mouse moves every sample
                s.mouseX = static_cast<int16_t>(1 + i % 7);
                mouseIn += s.mouseX;
                std::vector<std::pair<uint32_t, PadState>> fills;
                const uint32_t at = a.pushSample(s, &fills);
                b.pushSample(pressed(0x20));
                lastIsReturned = lastIsReturned && (fills.empty() ? at == MatchClient::kNoFrame : at == fills.back().first);
                repeats += fills.size() > 1u;
                skips += fills.empty();
                for (const auto &[frame, state] : fills)
                {
                    inOrder = inOrder && frame == next++;
                    filled[frame] = state;
                    mouseFilled += state.mouseX;
                }
                ok = waitFrameRunning(a, i, 5000) && waitFrameRunning(b, i, 5000);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        };
        run(60);
        rs.server.setTestRtt(150);   // the delay rises to 10 or more
        run(400);
        rs.server.setTestRtt(0);     // and comes back down
        run(600);
        CHECK(ok && inOrder && lastIsReturned);
        CHECK(repeats >= 5u && skips >= 4u);
        bool same = true;
        unsigned compared = 0;
        for (const auto &[frame, state] : filled)
            if (frame < i && frame + 200u >= i)   // still kept (waitFrame lets go of the frames 256 back)
                same = same && a.input(0, frame) == state && b.input(0, frame) == state, ++compared;
        CHECK(same && compared >= 150u);   // each fill is what the frame holds on both PCs
        // the mouse not yet carried is at most a fall's worth: every other movement reached a frame
        CHECK(mouseFilled <= mouseIn && mouseIn - mouseFilled <= 7);
    }

    TEST(match_delay_follows_the_ping_without_losing_a_frame)
    {
        ServerConfig cfg = testConfig();
        cfg.paceMs = 20;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err));
        CHECK(b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        MatchClient *cs[2] = {&a, &b};
        // a held button state that changes every 20 samples (steady most of the time, so the delay can step), counting down
        const auto sample = [](int player, uint32_t i) {
            PadState s;
            s.buttons = static_cast<uint16_t>(0x7000u - 0x1000u * static_cast<uint32_t>(player) - i / 20u);
            return s;
        };
        uint32_t i = 0, most = 0;
        bool ok = true, same = true, ordered = true;
        PadState last[2];
        const auto run = [&](uint32_t samples) {
            for (const uint32_t end = i + samples; i < end && ok; ++i)
            {
                for (int p = 0; p < 2; ++p)
                    cs[p]->pushSample(sample(p, i));
                for (MatchClient *c : cs)
                    ok = ok && waitFrameRunning(*c, i, 5000);
                most = std::max({most, a.delay(), b.delay()});
                // both PCs see the same input on every frame, and each player's frames are their samples in order: a step repeats or
                // skips only a steady sample, so the value never jumps over one
                for (int p = 0; p < 2 && ok; ++p)
                {
                    const PadState x = a.input(p, i);
                    same = same && x == b.input(p, i);
                    if (last[p] != PadState{})
                        ordered = ordered && x.buttons <= last[p].buttons && last[p].buttons - x.buttons <= 1;
                    last[p] = x;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        };
        run(60);
        rs.server.setTestRtt(150);   // 150 ms everywhere: (150 + 150) / 2 + 3 = 153 ms = 10 frames (more on a loaded machine)
        run(400);
        CHECK(ok && a.delay() >= 10u && b.delay() >= 10u);
        rs.server.setTestRtt(0);
        run(600);
        CHECK(ok && most >= 10u && a.delay() + 4u <= most && b.delay() + 4u <= most);   // back down (how far depends on the local ping)
        CHECK(same && ordered);
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // A PC that declares a rollback budget (Window) takes that many frames off the other player's delay; its own delay stays the path's,
    // since the other PC declared none. The clients see the inputs that arrived and predict the rest from the newest one
    TEST(match_rollback_budget_cuts_the_other_players_delay)
    {
        ServerConfig cfg = testConfig();
        cfg.paceMs = 20;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err));
        CHECK(b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        MatchClient *cs[2] = {&a, &b};
        uint32_t i = 0;
        bool ok = true;
        const auto run = [&](uint32_t samples) {
            for (const uint32_t end = i + samples; i < end && ok; ++i)
            {
                for (int q = 0; q < 2; ++q)
                    cs[q]->pushSample(pressed(static_cast<uint16_t>(0x10u << q)));   // steady: the delay can step
                for (MatchClient *c : cs)
                    ok = ok && waitFrameRunning(*c, i, 5000);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        };
        rs.server.setTestRtt(150);   // 153 ms of path: 10 frames each (more on a loaded machine)
        run(300);
        CHECK(ok && a.delay() >= 10u && a.delay() == b.delay());
        b.setBudget(2);
        run(300);
        CHECK(ok && a.delay() + 2u == b.delay());
        b.setBudget(0);
        run(300);
        CHECK(ok && a.delay() == b.delay());
        // what B sees of A: the frames that arrived, and the newest of them as the prediction for the rest
        PadState s;
        const uint32_t next = b.firstMissing();
        CHECK(next > i && b.arrived(0, next - 1u, s) && s == pressed(0x10u));
        CHECK(!b.arrived(0, next + 50u, s));
        CHECK(b.prediction(0) == pressed(0x10u));
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // a boot or stage-load stall right after Start delays pings while clients have not played yet: the server still reports Rtt,
    // but does not feed RttWindow or raise delay until every active player has played through the warmup window
    TEST(match_delay_ignores_rtt_spikes_before_warmup_completes)
    {
        ServerConfig cfg = testConfig();
        cfg.paceMs = 20;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err));
        CHECK(b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t startD = a.delay();
        CHECK(startD <= 3u && b.delay() == startD);

        // simulate a multi-second boot/load stall before either player submits live gameplay frames, and while only one has finished loading
        rs.server.setTestRtt(250);
        for (int i = 0; i < 25; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        for (uint32_t i = 0; i < 4; ++i)
            a.pushSample(pressed(0x1000));   // Ana finished loading and queued ahead; Bia is still loading
        for (int i = 0; i < 25; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(a.rttMs() >= 250u && b.rttMs() >= 250u);   // Rtt still updates during load
        CHECK(a.delay() == startD && b.delay() == startD);

        // load finishes and RTT settles before warmup completes: delay must stay at startD
        rs.server.setTestRtt(0);
        for (uint32_t i = 0; i < 65; ++i)
        {
            if (i >= 4)
                a.pushSample(pressed(0x1000));
            b.pushSample(pressed(0x2000));
            CHECK(waitFrameRunning(a, i, 5000) && waitFrameRunning(b, i, 5000));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(a.delay() <= startD && b.delay() <= startD);   // LAN may step down from startD (2) to 1, never up from the boot spike

        // once warmed up, a sustained real RTT increase raises delay as usual
        rs.server.setTestRtt(150);
        for (uint32_t i = 65; i < 265; ++i)
        {
            a.pushSample(pressed(0x1000));
            b.pushSample(pressed(0x2000));
            CHECK(waitFrameRunning(a, i, 5000) && waitFrameRunning(b, i, 5000));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(a.delay() >= 10u && b.delay() >= 10u);
        rs.server.setTestRtt(0);
    }

    // a member whose device can't compute 60 game frames a second (a phone: HELLO ... hz=30) puts a 2-player match in the game's
    // 30 Hz mode, and the delay counts 33 ms frames: 150 ms everywhere is (150 + 150) / 2 + 3 = 153 ms = 5 frames, not 10
    TEST(match_with_a_30hz_member_runs_at_30hz)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        rs.server.setTestRtt(150);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1}, 1, "b1", 0, {"", "hz=30"});
        CHECK(ms[0]->match.count("step") && ms[0]->match.at("step") == "2" && ms[1]->match.at("step") == "2");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        CHECK(a.delay() >= 5u && a.delay() <= 7u && a.delay() == b.delay());
        exchange(a, b, 100);
        CHECK(a.delay() >= 5u && a.delay() <= 7u && b.delay() >= 5u && b.delay() <= 7u);
        rs.server.setTestRtt(0);
    }

    // a member whose game freezes in the background holds everyone back and is taken out (Holdback): its page hears why, and the other
    // two play on (about 15 s)
    TEST(match_drops_a_member_away_too_long_and_the_others_play_on)
    {
        ServerConfig cfg = testConfig();
        cfg.forcedDelay = 2;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio"}, {3, 1, 2});
        MatchClient a, b, c;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err) && c.start(clientFor(cfg.port, *ms[2]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000) && waitStartedRunning(c, 5000));
        const uint32_t d = a.delay();
        uint32_t f = 0;
        // Caio is named once he has been alone at the back for most of his time away, so he goes away when his game freezes, whatever
        // the first 120 frames took on a loaded machine
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(40);
        while (c.status() == Status::Running && std::chrono::steady_clock::now() < until)
        {
            if (f == 120)   // after about 2 s Caio's game freezes in the background: no more input from it
                c.setAway(true);
            for (MatchClient *x : {&a, &b, &c})
                if (x != &c || f < 120)
                    x->pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            a.waitFrame(f, 50), b.waitFrame(f, 50);
            ++f;
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        CHECK(c.status() == Status::Rejected);
        CHECK(c.message().find("background") != std::string::npos);
        // the two left keep going: Caio is neutral from the frame he was dropped at
        bool going = true;
        for (const uint32_t end = f + 60; f < end && going; ++f)
        {
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            b.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            going = waitFrameRunning(a, f, 3000) && waitFrameRunning(b, f, 3000);
        }
        CHECK(going);
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // a member whose inputs keep arriving late slows a 2-player match to half its rate: after the first 10 s and a window of play the
    // page at wire level 3 hears who and that it looks like the device (a round trip like the other's); a member at level 2 (the level
    // below) hears nothing. When the member catches up the same page hears that nobody holds the match back. Nobody is dropped (a
    // 2-player match is never cut) and the match goes on (about 26 s)
    TEST(match_tells_wire_level_3_pages_who_holds_it_back)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1}, 1, "b1", 0, {"wire=" + std::to_string(p::kWire), "wire=2"});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t d = a.delay();
        uint32_t f = 0;
        const auto slowUntil = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < slowUntil)
        {
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            std::this_thread::sleep_for(std::chrono::milliseconds(33));   // Bia's input comes a frame of trail later, every frame
            b.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            a.waitFrame(f, 50), b.waitFrame(f, 50);
            ++f;
        }
        const auto fastUntil = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (std::chrono::steady_clock::now() < fastUntil)
        {
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            b.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            a.waitFrame(f, 50), b.waitFrame(f, 50);
            ++f;
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        const std::string code = ms[0]->match.at("lobby");
        std::vector<std::string> seen;
        for (std::string line = readUntil(ms[0]->socket, "HOLD", 1000); !line.empty(); line = readUntil(ms[0]->socket, "HOLD", 300))
            seen.push_back(line);
        CHECK(!seen.empty() && seen.front() == "HOLD " + code + " 1 device");
        CHECK(!seen.empty() && seen.back() == "HOLD " + code + " -");
        CHECK(readUntil(ms[1]->socket, "HOLD", 300).empty());
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // the note goes with the member it names: when that member leaves the match the others hear that nobody holds it back
    TEST(match_clears_the_hold_note_when_the_named_member_leaves)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1}, 1, "b1", 0, {"wire=" + std::to_string(p::kWire), "wire=" + std::to_string(p::kWire)});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t d = a.delay();
        const std::string code = ms[0]->match.at("lobby");
        uint32_t f = 0;
        std::string line;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(45);
        while (line.empty() && std::chrono::steady_clock::now() < until)
        {
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
            b.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            a.waitFrame(f, 50), b.waitFrame(f, 50);
            ++f;
            line = readUntil(ms[0]->socket, "HOLD", 1);
        }
        if (line != "HOLD " + code + " 1 device")   // #349: what came instead (none in 45 s, another slot, or the connection named)
            std::fprintf(stderr, "  the hold note after %u frames: [%s]\n", f, line.c_str());
        CHECK(line == "HOLD " + code + " 1 device");
        b.stop();
        CHECK(readUntil(ms[0]->socket, "HOLD", 3000) == "HOLD " + code + " -");
    }

    TEST(match_survives_lost_input_packets)
    {
        ServerConfig cfg = testConfig();
        cfg.dropInputPercent = 30;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        ca.dropInputPercent = cb.dropInputPercent = 30;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        exchange(a, b, 200);
    }

    TEST(match_rejects_unknown_tokens_and_other_configs)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient bad;
        std::string err;
        Member fake;
        fake.match["token"] = "0000000000000000";
        CHECK(bad.start(clientFor(cfg.port, fake), err));
        CHECK(!waitStartedRunning(bad, 1500, false) && bad.status() == Status::Rejected);
        CHECK(bad.message().find("token") != std::string::npos);

        MatchClient a, b;
        CHECK(a.start(clientFor(cfg.port, *ms[0], "cfgA"), err));
        // the server keeps the config of whoever joined first: b only starts after a has joined
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (a.status() != Status::Waiting && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(a.status() == Status::Waiting);
        CHECK(b.start(clientFor(cfg.port, *ms[1], "cfgB"), err));
        CHECK(!waitStartedRunning(b, 1500, false) && b.status() == Status::Rejected);
        CHECK(b.message().find("configuration") != std::string::npos);

        // the same settings with other mods: the refusal says the mods differ
        auto ms2 = formMatch(cfg.port, {"Caio", "Duda"}, {3, 1});
        MatchClient c, d;
        CHECK(c.start(clientFor(cfg.port, *ms2[0], "1111:aaaa"), err));
        const auto until2 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (c.status() != Status::Waiting && std::chrono::steady_clock::now() < until2)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(c.status() == Status::Waiting);
        CHECK(d.start(clientFor(cfg.port, *ms2[1], "1111:bbbb"), err));
        CHECK(!waitStartedRunning(d, 1500, false) && d.status() == Status::Rejected);
        CHECK(d.message().find("game configuration differs from the others: the mods (creations) differ") != std::string::npos);
    }

    // A refused seat (other build or settings) never becomes a neutral opponent: the match does not start, even after the join
    // timeout that drops players who never arrive, and the players already in are told who could not join and why
    TEST(match_never_starts_when_a_seat_was_refused)
    {
        ServerConfig cfg = testConfig();
        cfg.joinTimeoutMs = 1500;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0], "1111:aaaa"), err));
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (a.status() != Status::Waiting && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(a.status() == Status::Waiting);
        CHECK(b.start(clientFor(cfg.port, *ms[1], "1111:bbbb"), err));
        CHECK(!waitStartedRunning(b, 1500, false) && b.status() == Status::Rejected);
        CHECK(!waitStartedRunning(a, 3000, false));   // past the join timeout
        CHECK(a.status() == Status::Rejected);
        CHECK(a.message().find("Bia") != std::string::npos);
        CHECK(a.message().find("the mods (creations) differ") != std::string::npos);
    }

    TEST(match_drops_a_player_that_leaves_at_an_agreed_frame)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t d = a.delay();
        for (uint32_t f = 0; f < 50; ++f)
            b.pushLocal(f + d, pressed(1));
        CHECK(b.waitAcked(3000));
        b.stop();
        for (uint32_t f = 0; f < 80; ++f)
            a.pushLocal(f + d, pressed(2));
        CHECK(waitFrameRunning(a, d + 79, 5000));
        CHECK(a.dropFrame(1) == d + 50);
        CHECK(a.input(1, d + 49) == pressed(1) && a.input(1, d + 50) == PadState{});
    }

    TEST(proto_away_roundtrip)
    {
        p::Away a{2, true};
        p::Away ab;
        CHECK(p::decode(p::encode(a), ab) && ab.player == 2 && ab.away);
        p::Away back{1, false};
        CHECK(p::decode(p::encode(back), ab) && ab.player == 1 && !ab.away);
    }

    // true once `cond` holds, polling for up to 3 s
    template <typename F> bool soon(F cond)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!cond())
        {
            if (std::chrono::steady_clock::now() > until)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }

    // a player whose game goes to the background (a hidden browser tab) tells the others through the server, so their "Waiting for"
    // message says why; coming back clears it
    TEST(match_tells_the_others_a_player_is_away)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t f = a.delay() + 10;   // nobody has sent this frame yet
        CHECK(a.waitingText(f) == "Waiting for Ana, Bia");
        b.setAway(true);
        CHECK(soon([&] { return a.away(1); }));
        CHECK(a.waitingText(f) == "Waiting for Ana, Bia (their game tab is in the background)");
        b.setAway(false);
        CHECK(soon([&] { return !a.away(1); }));
        CHECK(a.waitingText(f) == "Waiting for Ana, Bia");
    }

    TEST(match_stops_both_peers_on_a_state_hash_mismatch)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        a.sendHash(30, 111);
        b.sendHash(30, 111);
        // the block hashes that went with the total: the server names the blocks that differ (index and guest address)
        std::vector<uint64_t> blocksA(256, 7), blocksB(256, 7);
        blocksB[5] = 8, blocksB[131] = 9;
        a.sendHash(60, 222, blocksA);
        b.sendHash(60, 223, blocksB);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((a.status() != Status::Desynced || b.status() != Status::Desynced) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(a.status() == Status::Desynced && b.status() == Status::Desynced);
        CHECK(a.desyncFrame() == 60u);
        CHECK(a.message() == "desync: state differs on frame 60: Ana vs Bia; blocks 5 (0x00a0000), 131 (0x1060000)");
        CHECK(!a.waitFrame(a.delay(), 200));   // desynced: no new frame runs
    }

    // three players, one whose state differs: only that one is taken out (told their game went out of sync), the other two play on
    TEST(match_takes_out_only_the_member_whose_state_differs)
    {
        ServerConfig cfg = testConfig();
        cfg.forcedDelay = 2;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio"}, {3, 1, 2});
        MatchClient a, b, c;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err) && c.start(clientFor(cfg.port, *ms[2]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000) && waitStartedRunning(c, 5000));
        std::vector<uint64_t> same(256, 7), odd(256, 7);
        odd[9] = 8;
        a.sendHash(31, 500, same);
        b.sendHash(31, 500, same);
        c.sendHash(31, 501, odd);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (c.status() == Status::Running && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(c.status() == Status::Desynced);   // its game logs its differing blocks, as on any desync
        CHECK(c.desyncFrame() == 31u);
        CHECK(c.message().find("out of sync") != std::string::npos);
        CHECK(c.message().find("frame 31") != std::string::npos);
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
        // the member taken out is not heard any more: its Away reaches nobody
        c.setAway(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(!a.away(2) && !b.away(2));
        // the two left keep going (Caio neutral from the frame he was taken out at)
        const uint32_t d = a.delay();
        bool going = true;
        for (uint32_t f = 0; f < 60 && going; ++f)
        {
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            b.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
            going = waitFrameRunning(a, f, 3000) && waitFrameRunning(b, f, 3000);
        }
        CHECK(going);
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // Two members differ from a majority of three on frame 31, and frame 63 is complete in the same pass (the sixth player, whose
    // hashes both frames waited on, leaves): both are taken out on frame 31, the first frame they differed on
    TEST(match_takes_out_every_differing_member_on_the_same_frame)
    {
        ServerConfig cfg = testConfig();
        cfg.forcedDelay = 2;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio", "Duda", "Edu", "Fabi"}, {3, 1, 2, 5, 4, 7});
        MatchClient c[6];
        std::string err;
        bool started = true;
        for (int i = 0; i < 6; ++i)
            started = started && c[i].start(clientFor(cfg.port, *ms[static_cast<size_t>(i)]), err);
        for (MatchClient &x : c)
            started = started && waitStartedRunning(x, 5000);
        CHECK(started);
        for (int i = 0; i < 5; ++i)
        {
            c[i].sendHash(31, i < 3 ? 500u : 501u + static_cast<uint64_t>(i));
            c[i].sendHash(63, i < 3 ? 600u : 601u + static_cast<uint64_t>(i));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        c[5].stop();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((c[3].status() == Status::Running || c[4].status() == Status::Running) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(c[3].status() == Status::Desynced && c[4].status() == Status::Desynced);
        CHECK(c[3].desyncFrame() == 31u && c[4].desyncFrame() == 31u);
        for (int i = 0; i < 3; ++i)
            CHECK(c[i].status() == Status::Running);
    }

    // The same, with a third member who differs only on the later frame 63: Ana and Bia 600, Caio 601, Duda and Edu (out on 31) 603
    // and 604. Had Edu still voted on 63 when Duda left, 2 of 4 would be no majority and the match would stop for everyone; with both
    // out first, 2 of 3 is a majority and only Caio is taken out, on 63
    TEST(match_judges_a_later_frame_without_the_members_already_taken_out)
    {
        ServerConfig cfg = testConfig();
        cfg.forcedDelay = 2;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio", "Duda", "Edu", "Fabi"}, {3, 1, 2, 5, 4, 7});
        MatchClient c[6];
        std::string err;
        bool started = true;
        for (int i = 0; i < 6; ++i)
            started = started && c[i].start(clientFor(cfg.port, *ms[static_cast<size_t>(i)]), err);
        for (MatchClient &x : c)
            started = started && waitStartedRunning(x, 5000);
        CHECK(started);
        const uint64_t f31[5] = {500, 500, 500, 501, 502}, f63[5] = {600, 600, 601, 603, 604};
        for (int i = 0; i < 5; ++i)
        {
            c[i].sendHash(31, f31[i]);
            c[i].sendHash(63, f63[i]);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        c[5].stop();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        // each member's client reads its own verdict on its own thread: wait for all three taken out, not only Caio
        while ((c[2].status() == Status::Running || c[3].status() == Status::Running || c[4].status() == Status::Running) &&
               std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(c[3].desyncFrame() == 31u && c[4].desyncFrame() == 31u);
        CHECK(c[2].status() == Status::Desynced && c[2].desyncFrame() == 63u);
        CHECK(c[2].message().find("taken out") != std::string::npos);
        CHECK(c[0].status() == Status::Running && c[1].status() == Status::Running);
    }

    // a member who leaves before sending a frame's hash is left out of that frame's vote: the two who agree play on
    TEST(match_plays_on_when_a_member_leaves_mid_vote)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio"}, {3, 1, 2});
        MatchClient a, b, c;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err) && c.start(clientFor(cfg.port, *ms[2]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000) && waitStartedRunning(c, 5000));
        a.sendHash(31, 500);
        b.sendHash(31, 500);
        c.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // two against two: nothing says which half is right, so the match ends for everyone
    TEST(match_stops_everyone_on_a_two_against_two_mismatch)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio", "Duda"}, {3, 1, 2, 4});
        MatchClient a, b, c, d;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err) && c.start(clientFor(cfg.port, *ms[2]), err) &&
              d.start(clientFor(cfg.port, *ms[3]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000) && waitStartedRunning(c, 5000) && waitStartedRunning(d, 5000));
        a.sendHash(31, 500);
        b.sendHash(31, 500);
        c.sendHash(31, 501);
        d.sendHash(31, 501);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((a.status() != Status::Desynced || d.status() != Status::Desynced) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        for (MatchClient *x : {&a, &b, &c, &d})
            CHECK(x->status() == Status::Desynced);
    }

    // ---- WebSocket (the browser version's transport) ----

    std::vector<uint8_t> bytesOf(const std::string &s) { return std::vector<uint8_t>(s.begin(), s.end()); }

    // WOTM_NET: host[:port] for ENet, or a whole ws:// / wss:// URL (its colons are not a port)
    TEST(server_address_splits_host_and_port)
    {
        std::string host;
        uint16_t port = 0;
        wotm_net::splitServerAddress("10.0.0.5:7790", host, port);
        CHECK(host == "10.0.0.5" && port == 7790);
        wotm_net::splitServerAddress("example.org", host, port);
        CHECK(host == "example.org" && port == p::kDefaultPort);
        wotm_net::splitServerAddress("wss://example.org/match", host, port);
        CHECK(host == "wss://example.org/match" && port == p::kDefaultPort);
        wotm_net::splitServerAddress("ws://127.0.0.1:7780/match", host, port);
        CHECK(host == "ws://127.0.0.1:7780/match" && port == p::kDefaultPort);
    }

    TEST(ws_accept_key_matches_rfc_example)
    {
        CHECK(wotm_net::ws::acceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    }

    TEST(ws_handshake_parses_path_and_key)
    {
        const std::string req = "GET /match HTTP/1.1\r\nHost: example\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
        const auto h = wotm_net::ws::parseHandshake(req);
        CHECK(h.has_value());
        CHECK(h && h->path == "/match");
        CHECK(h && h->key == "dGhlIHNhbXBsZSBub25jZQ==");
        CHECK(!wotm_net::ws::parseHandshake("GET / HTTP/1.1\r\nHost: example\r\n\r\n").has_value());   // not an upgrade
        CHECK(!wotm_net::ws::parseHandshake("POST /match HTTP/1.1\r\nUpgrade: websocket\r\nSec-WebSocket-Key: x\r\n\r\n").has_value());
        // a proxy (Caddy) may send the header names in another case
        const auto lower = wotm_net::ws::parseHandshake("GET /lobby HTTP/1.1\r\nupgrade: WebSocket\r\nsec-websocket-key: abc\r\n\r\n");
        CHECK(lower && lower->path == "/lobby" && lower->key == "abc");
        const auto ua = wotm_net::ws::parseHandshake("GET /lobby HTTP/1.1\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n"
                                                     "User-Agent: Mozilla/5.0 (Linux; Android 15; Pixel 9 Pro XL)\r\n\r\n");
        CHECK(ua && ua->userAgent == "Mozilla/5.0 (Linux; Android 15; Pixel 9 Pro XL)");
        CHECK(lower && lower->userAgent.empty());
    }

    // the client's address behind the proxy: Cloudflare's CF-Connecting-IP, else the first X-Forwarded-For hop (what Caddy sets for a
    // client that reaches it directly); text that is not an address is ignored
    TEST(handshake_reads_the_clients_address_from_the_proxy_headers)
    {
        const auto addr = [](const std::string &headers) {
            const auto h = wotm_net::ws::parseHandshake("GET /lobby HTTP/1.1\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n" + headers + "\r\n");
            return h ? h->clientAddress : std::string("<refused>");
        };
        CHECK(addr("") == "");
        CHECK(addr("CF-Connecting-IP: 198.51.100.7\r\n") == "198.51.100.7");
        CHECK(addr("cf-connecting-ip: 2001:db8::1\r\n") == "2001:db8::1");
        CHECK(addr("X-Forwarded-For: 203.0.113.9\r\n") == "203.0.113.9");
        CHECK(addr("X-Forwarded-For: 203.0.113.9, 10.0.0.2\r\n") == "203.0.113.9");
        CHECK(addr("X-Forwarded-For: 203.0.113.9\r\nCF-Connecting-IP: 198.51.100.7\r\n") == "198.51.100.7");
        CHECK(addr("CF-Connecting-IP: <script>\r\n") == "");
        CHECK(addr("CF-Connecting-IP: 198.51.100.7 \t\r\n") == "198.51.100.7");   // trailing blanks
        CHECK(addr("CF-Connecting-IP: 2001:DB8::A\r\n") == "2001:db8::a");         // one spelling per address
        CHECK(addr("X-Forwarded-For:  203.0.113.9 ,10.0.0.2\r\n") == "203.0.113.9");
        // a CF-Connecting-IP that is there but not an address is no reason to take X-Forwarded-For: through Cloudflare that is a shared edge
        CHECK(addr("CF-Connecting-IP: junk!\r\nX-Forwarded-For: 203.0.113.9\r\n") == "");
        CHECK(addr("CF-Connecting-IP: " + std::string(60, '1') + "\r\n") == "");
        // the proxy's own address is the TCP peer: only then is the header believed
        CHECK(p::clientAddress("127.0.0.1", "198.51.100.7") == "198.51.100.7");
        CHECK(p::clientAddress("127.0.0.1", "") == "");
        CHECK(p::clientAddress("203.0.113.5", "198.51.100.7") == "203.0.113.5");
        CHECK(p::clientAddress("203.0.113.5", "") == "203.0.113.5");
    }

    // the Host a request was sent to (lower case, without a port): which hostname the client reached
    TEST(handshake_reads_the_host_the_client_asked_for)
    {
        const auto host = [](const std::string &headers) {
            const auto h = wotm_net::ws::parseHandshake("GET /lobby HTTP/1.1\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n" + headers + "\r\n");
            return h ? h->host : std::string("<refused>");
        };
        CHECK(host("") == "");
        CHECK(host("Host: ws.playwotm.com\r\n") == "ws.playwotm.com");
        CHECK(host("host: WS.PlayWotm.com:443\r\n") == "ws.playwotm.com");
        CHECK(host("Host: 127.0.0.1:7780\r\n") == "127.0.0.1");
        CHECK(host("Host: <s>\r\n") == "");
        CHECK(host("Host: w s.playwotm.com\r\n") == "");   // blanks only around the name
    }

    // which path a connection really took: the hostname it reached and Cloudflare's header are evidence, the page's claim only fills in
    // when there is none; a page that said direct but arrived through Cloudflare fell back
    TEST(resolve_via_trusts_the_connection_over_the_claim)
    {
        CHECK(p::resolveVia("direct", "ws.playwotm.com", "BR") == "fallback");   // Cloudflare's header proves the proxy, whatever host it was asked for
        CHECK(p::resolveVia("direct", "ws.playwotm.com", "") == "direct");
        CHECK(p::resolveVia("proxied", "ws.playwotm.com", "") == "direct");
        CHECK(p::resolveVia("", "ws.playwotm.com", "") == "direct");
        CHECK(p::resolveVia("direct", "playwotm.com", "BR") == "fallback");
        CHECK(p::resolveVia("fallback", "playwotm.com", "BR") == "fallback");
        CHECK(p::resolveVia("proxied", "playwotm.com", "BR") == "proxied");
        CHECK(p::resolveVia("", "playwotm.com", "BR") == "proxied");
        CHECK(p::resolveVia("direct", "127.0.0.1", "") == "direct");
        CHECK(p::resolveVia("fallback", "127.0.0.1", "") == "fallback");
        CHECK(p::resolveVia("sideways", "127.0.0.1", "") == "");
        CHECK(p::resolveVia("", "", "") == "");
    }

    // Cloudflare's country of the client (CF-IPCountry: two letters, or XX and T1): kept upper case, anything else is no country
    TEST(handshake_reads_the_clients_country_from_cloudflare)
    {
        const auto country = [](const std::string &headers) {
            const auto h = wotm_net::ws::parseHandshake("GET /lobby HTTP/1.1\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n" + headers + "\r\n");
            return h ? h->country : std::string("<refused>");
        };
        CHECK(country("") == "");
        CHECK(country("CF-IPCountry: BR\r\n") == "BR");
        CHECK(country("cf-ipcountry: jp\r\n") == "JP");
        CHECK(country("CF-IPCountry: T1\r\n") == "T1");
        CHECK(country("CF-IPCountry: USA\r\n") == "");
        CHECK(country("CF-IPCountry: <s>\r\n") == "");
        CHECK(country("CF-IPCountry: \r\n") == "");
    }

    // the daily visitor count: connections and distinct clients per UTC day by country, kept as salted hashes whose salt is dropped at the
    // end of the day, so no address is stored or logged
    TEST(visitor_counter_counts_connections_and_distinct_clients_by_country)
    {
        uint64_t salts = 0;
        wotm_net::VisitorCounter v([&] { return ++salts; });
        v.rollTo(20000);
        CHECK(v.summary() == "day=2024-10-04 connections=0 visitors=0 countries=-");
        v.record("198.51.100.7", "BR");
        v.record("198.51.100.7", "BR");   // a reload or a second socket of the same page visit
        v.record("198.51.100.8", "US");
        v.record("198.51.100.9", "US");
        v.record("", "");                 // no address: a connection, but nobody to tell apart
        CHECK(v.summary() == "day=2024-10-04 connections=5 visitors=3 countries=BR:1,US:2");
        v.record("198.51.100.10", "");
        CHECK(v.summary() == "day=2024-10-04 connections=6 visitors=4 countries=-:1,BR:1,US:2");
    }

    TEST(visitor_counter_starts_a_fresh_day_with_a_fresh_salt)
    {
        uint64_t salts = 0;
        wotm_net::VisitorCounter v([&] { return ++salts; });
        CHECK(v.rollTo(20000).empty());   // the first day has no finished day before it
        v.record("198.51.100.7", "BR");
        CHECK(v.rollTo(20000).empty());   // same day: nothing finished
        CHECK(v.rollTo(20001) == "day=2024-10-04 connections=1 visitors=1 countries=BR:1");
        v.record("198.51.100.7", "BR");   // the same client counts again on the new day
        CHECK(v.summary() == "day=2024-10-05 connections=1 visitors=1 countries=BR:1");
        CHECK(salts == 2);
    }

    // a clock stepped back across midnight is not a new day, and a client is hashed with a salt even before the first day is set
    TEST(visitor_counter_ignores_a_clock_that_steps_back)
    {
        uint64_t salts = 0;
        wotm_net::VisitorCounter v([&] { return ++salts; });
        v.record("198.51.100.7", "BR");
        CHECK(salts == 1);
        v.rollTo(20001);
        v.record("198.51.100.8", "US");
        CHECK(v.rollTo(20000).empty());
        CHECK(v.summary() == "day=2024-10-05 connections=1 visitors=1 countries=US:1");
        CHECK(salts == 1);
    }

    // only a two-character upper case country code (or T1) becomes a country; anything else is "-", so the log line and the number of
    // countries stay bounded whatever a caller passes
    TEST(visitor_counter_accepts_only_country_codes)
    {
        uint64_t salts = 0;
        wotm_net::VisitorCounter v([&] { return ++salts; });
        v.rollTo(20000);
        v.record("198.51.100.1", "T1");
        v.record("198.51.100.2", "br");
        v.record("198.51.100.3", "USA");
        v.record("198.51.100.4", "B,");
        v.record("198.51.100.5", "A\nB");
        v.record("2001:db8::1", "DE");
        v.record("2001:db8::2", "DE");
        CHECK(v.summary() == "day=2024-10-04 connections=7 visitors=7 countries=-:4,DE:2,T1:1");
    }

    // past the limit a connection is only counted: the set of clients (memory on a small VM) stays bounded, and a new day frees it
    TEST(visitor_counter_stops_tracking_clients_at_its_limit)
    {
        uint64_t salts = 0;
        wotm_net::VisitorCounter v([&] { return ++salts; }, 3);
        v.rollTo(20000);
        for (int i = 0; i < 5; ++i)
            v.record("198.51.100." + std::to_string(i), "BR");
        v.record("198.51.100.0", "BR");   // already tracked: still not a new visitor
        CHECK(v.summary() == "day=2024-10-04 connections=6 visitors=3 countries=BR:3 untracked=2");
        v.rollTo(20001);
        v.record("198.51.100.4", "BR");
        CHECK(v.summary() == "day=2024-10-05 connections=1 visitors=1 countries=BR:1");
    }

    // a phone or tablet's browser (its lobby WebSocket's User-Agent) plays online at 30 Hz, whatever its page says
    TEST(half_rate_user_agents_are_phones_and_tablets)
    {
        CHECK(p::halfRateUserAgent("Mozilla/5.0 (Linux; Android 15; Pixel 9 Pro XL) AppleWebKit/537.36 (KHTML, like Gecko) "
                                   "Chrome/131.0.0.0 Mobile Safari/537.36"));
        CHECK(p::halfRateUserAgent("Mozilla/5.0 (Linux; Android 14; SM-X710) AppleWebKit/537.36 (KHTML, like Gecko) "
                                   "Chrome/131.0.0.0 Safari/537.36"));   // an Android tablet
        CHECK(!p::halfRateUserAgent("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) "
                                    "Chrome/131.0.0.0 Safari/537.36"));
        CHECK(!p::halfRateUserAgent("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"));
        CHECK(!p::halfRateUserAgent(""));
    }

    TEST(ws_frame_roundtrip_masked)
    {
        using namespace wotm_net::ws;
        const std::vector<uint8_t> payload = bytesOf("hello lockstep");
        const std::vector<uint8_t> wire = encode(kBinary, payload.data(), payload.size(), true);
        FrameParser p(true);
        p.feed(wire.data(), wire.size());
        Frame f;
        CHECK(p.next(f) == FrameParser::Result::Ok);
        CHECK(f.opcode == kBinary && f.payload == payload);
        CHECK(p.next(f) == FrameParser::Result::NeedMore);
    }

    TEST(ws_frame_sizes_use_the_long_length_forms)
    {
        using namespace wotm_net::ws;
        for (size_t n : {size_t(125), size_t(126), size_t(300), size_t(65535)})
        {
            const std::vector<uint8_t> payload(n, 0x5A);
            const std::vector<uint8_t> wire = encode(kBinary, payload.data(), payload.size(), false);
            FrameParser p(false);   // a client reads the server's unmasked frames
            p.feed(wire.data(), wire.size());
            Frame f;
            CHECK(p.next(f) == FrameParser::Result::Ok && f.payload.size() == n);
        }
    }

    TEST(ws_frame_split_across_feeds)
    {
        using namespace wotm_net::ws;
        const std::vector<uint8_t> wire = encode(kText, reinterpret_cast<const uint8_t *>("LIST"), 4, true);
        FrameParser p(true);
        Frame f;
        for (size_t i = 0; i + 1 < wire.size(); ++i)
        {
            p.feed(&wire[i], 1);
            CHECK(p.next(f) == FrameParser::Result::NeedMore);
        }
        p.feed(&wire.back(), 1);
        CHECK(p.next(f) == FrameParser::Result::Ok && f.opcode == kText && f.payload == bytesOf("LIST"));
    }

    TEST(ws_fragmented_message_is_joined)
    {
        using namespace wotm_net::ws;
        std::vector<uint8_t> wire = encode(kText, reinterpret_cast<const uint8_t *>("HEL"), 3, true, false);
        const std::vector<uint8_t> rest = encode(kContinuation, reinterpret_cast<const uint8_t *>("LO 4"), 4, true, true);
        wire.insert(wire.end(), rest.begin(), rest.end());
        FrameParser p(true);
        p.feed(wire.data(), wire.size());
        Frame f;
        CHECK(p.next(f) == FrameParser::Result::Ok && f.opcode == kText && f.payload == bytesOf("HELLO 4"));
    }

    TEST(ws_rejects_unmasked_client_frame)
    {
        using namespace wotm_net::ws;
        const std::vector<uint8_t> wire = encode(kText, reinterpret_cast<const uint8_t *>("LIST"), 4, false);
        FrameParser p(true);   // the server requires masked frames (RFC 6455 5.1)
        p.feed(wire.data(), wire.size());
        Frame f;
        CHECK(p.next(f) == FrameParser::Result::Error);
    }

    TEST(ws_rejects_oversized_frame)
    {
        using namespace wotm_net::ws;
        const std::vector<uint8_t> payload(kMaxMessage + 1, 1);
        const std::vector<uint8_t> wire = encode(kBinary, payload.data(), payload.size(), true);
        FrameParser p(true);
        p.feed(wire.data(), 16);   // the header alone is enough to refuse it
        Frame f;
        CHECK(p.next(f) == FrameParser::Result::Error);
    }

    TEST(ws_ping_pong_and_close_opcodes)
    {
        using namespace wotm_net::ws;
        std::vector<uint8_t> wire = encode(kPing, reinterpret_cast<const uint8_t *>("12345678"), 8, true);
        const std::vector<uint8_t> close = encode(kClose, nullptr, 0, true);
        wire.insert(wire.end(), close.begin(), close.end());
        FrameParser p(true);
        p.feed(wire.data(), wire.size());
        Frame f;
        CHECK(p.next(f) == FrameParser::Result::Ok && f.opcode == kPing && f.payload == bytesOf("12345678"));
        CHECK(p.next(f) == FrameParser::Result::Ok && f.opcode == kClose && f.payload.empty());
    }

    // a server with its WebSocket listener on (the browser version's lobby and match, behind the web server's proxy)
    ServerConfig wsTestConfig()
    {
        ServerConfig c = testConfig();
        c.wsPort = freePort();
        return c;
    }

    std::string wsUrl(const ServerConfig &c, const std::string &path) { return "ws://127.0.0.1:" + std::to_string(c.wsPort) + path; }

    // a browser in the lobby: the same lines as TCP, one per text frame
    // each connection may queue sends the server can't get out yet, so the server holds a bounded number of them: past its cap from one
    // client address, or past its cap in all, a new one hears why and is closed (a TCP or browser lobby alike)
    TEST(server_refuses_connections_past_its_caps)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.maxConnectionsPerAddress = 2;
        RunningServer rs(cfg);
        const std::string from = "CF-Connecting-IP: 198.51.100.7\r\n";   // browsers behind the proxy, from one address
        wotm_net::WsLink w[3];
        std::string err;
        for (int i = 0; i < 2; ++i)   // one after the other, so the third is the one past the cap
        {
            CHECK(w[i].connect(wsUrl(cfg, "/lobby"), 2000, err, from));
            w[i].sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
            CHECK(readUntil(w[i], "WELCOME").rfind("WELCOME", 0) == 0u);
        }
        CHECK(w[2].connect(wsUrl(cfg, "/lobby"), 2000, err, from));
        CHECK(readUntil(w[2], "ERROR").rfind("ERROR server-busy", 0) == 0u);
        wotm_net::WsLink other;   // another address is still welcome
        CHECK(other.connect(wsUrl(cfg, "/lobby"), 2000, err, "CF-Connecting-IP: 198.51.100.8\r\n"));
        other.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(other, "WELCOME").rfind("WELCOME", 0) == 0u);

        ServerConfig all = wsTestConfig();
        all.maxConnections = 2;
        RunningServer rs2(all);
        LineSocket d, e, f;
        CHECK(hello(d, all.port).rfind("WELCOME", 0) == 0u);
        CHECK(hello(e, all.port).rfind("WELCOME", 0) == 0u);
        CHECK(f.connect("127.0.0.1", all.port, 2000));
        CHECK(readUntil(f, "ERROR").rfind("ERROR server-busy", 0) == 0u);
    }

    // a browser connection that never finishes its WebSocket handshake is closed after handshakeMs: idle half-open connections don't
    // hold the server's places
    TEST(server_closes_a_connection_that_never_finishes_its_handshake)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.maxConnections = 1;
        cfg.handshakeMs = 300;
        RunningServer rs(cfg);
        LineSocket idle;
        CHECK(idle.connect("127.0.0.1", cfg.wsPort, 2000));
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        wotm_net::WsLink w;
        std::string err;
        CHECK(w.connect(wsUrl(cfg, "/lobby"), 2000, err));
        w.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(w, "WELCOME").rfind("WELCOME", 0) == 0u);
    }

    TEST(ws_lobby_member_joins_a_tcp_members_lobby)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(code.size() == 4u);
        wotm_net::WsLink b;
        std::string err;
        CHECK(b.connect(wsUrl(cfg, "/lobby"), 2000, err));
        b.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(b, "WELCOME") == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,") == "MEMBERS " + code + " Ana Ana:3,Bia:1");
        a.sendLine("START");
        const auto mb = p::keyValues(p::words(readUntil(b, "MATCH")));
        CHECK(mb.count("you") && mb.at("you") == "1");
    }

    // a removed member can't come back from the same address under another name, though a different address (a proxy's header) can join;
    // the server believes the header only from a loopback peer
    TEST(ws_lobby_ban_follows_the_clients_address_behind_the_proxy)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        const auto viaProxy = [&](wotm_net::WsLink &l, const std::string &address) {
            std::string err;
            CHECK(l.connect(wsUrl(cfg, "/lobby"), 2000, err, "CF-Connecting-IP: " + address + "\r\n"));
            l.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
            CHECK(readUntil(l, "WELCOME").rfind("WELCOME", 0) == 0);
        };
        wotm_net::WsLink bia, bia2, dee;
        viaProxy(bia, "198.51.100.7");
        bia.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(bia, "JOINED") == "JOINED " + code);
        a.sendLine("KICK Bia");
        CHECK(readUntil(bia, "KICKED").rfind("KICKED " + code, 0) == 0);
        viaProxy(bia2, "198.51.100.7");
        bia2.sendLine("JOIN " + code + " Bia2 1");
        CHECK(readUntil(bia2, "ERROR").rfind("ERROR you were removed from this lobby", 0) == 0);
        viaProxy(dee, "198.51.100.8");
        dee.sendLine("JOIN " + code + " Dee 1");
        CHECK(readUntil(dee, "JOINED") == "JOINED " + code);
    }

    // a waiting lobby tells its members each one's round trip: measured for a browser (WebSocket pings), "-" for a TCP member
    TEST(ws_lobby_members_see_each_others_ping)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        wotm_net::WsLink b;
        std::string err;
        CHECK(b.connect(wsUrl(cfg, "/lobby"), 2000, err));
        b.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(b, "WELCOME") == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        std::string pings, line;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < until)
        {
            b.pump();   // answers the server's pings
            if (!a.readLine(line, 50) || line.rfind("PINGS " + code + " ", 0) != 0 || line.find("Bia:") == std::string::npos)
                continue;
            pings = line;   // the first ones may come before Bia's first pong
            if (line.find("Bia:-") == std::string::npos)
                break;
        }
        CHECK(pings.rfind("PINGS " + code + " Ana:-,Bia:", 0) == 0);
        CHECK(pings.find("Bia:-") == std::string::npos);
        CHECK(pings.find_first_not_of("0123456789", pings.find("Bia:") + 4) == std::string::npos);
    }

    // Server::poll waits for any of its sockets, not only ENet's: a browser's ping is answered as it arrives, however long the poll may
    // wait (its round trip is the input delay's measure, and its inputs come the same way)
    TEST(ws_ping_is_answered_without_waiting_out_the_poll)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg, 1000);
        CHECK(rs.ok);
        for (int i = 0; i < 5; ++i)
        {
            wotm_net::WsLink b;
            std::string err;
            CHECK(b.connect(wsUrl(cfg, "/lobby"), 2000, err));
            b.ping();
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (b.pingMs() < 0 && std::chrono::steady_clock::now() < until)
            {
                b.waitReadable(20);
                b.pump();
            }
            CHECK(b.pingMs() >= 0 && b.pingMs() < 150);   // waiting out the poll would be up to 1000 ms
        }
    }

    // the owner hands the lobby to another member (OWNER <name>): MEMBERS names the new owner to everyone and only the new owner may
    // change the settings and start; a guest, a stranger, oneself and a name that is not a member are refused
    TEST(lobby_owner_hands_the_lobby_to_another_member)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a, b, c;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(hello(b, cfg.port) == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,") == "MEMBERS " + code + " Ana Ana:3,Bia:1");

        b.sendLine("OWNER Bia");
        CHECK(readUntil(b, "ERROR") == "ERROR only the lobby owner can hand the lobby to someone else");
        a.sendLine("OWNER Ana");
        CHECK(readUntil(a, "ERROR") == "ERROR you are the owner already");
        a.sendLine("OWNER Zed");
        CHECK(readUntil(a, "ERROR") == "ERROR Zed is not in this lobby");
        CHECK(hello(c, cfg.port) == "WELCOME 1");
        c.sendLine("OWNER Bia");
        CHECK(readUntil(c, "ERROR") == "ERROR join a lobby first");

        a.sendLine("OWNER Bia");
        CHECK(readUntil(a, "MEMBERS " + code + " Bia ") == "MEMBERS " + code + " Bia Ana:3,Bia:1");
        CHECK(readUntil(b, "MEMBERS " + code + " Bia ") == "MEMBERS " + code + " Bia Ana:3,Bia:1");
        a.sendLine("SET wins=3");
        CHECK(readUntil(a, "ERROR").find("owner") != std::string::npos);
        a.sendLine("START");
        CHECK(readUntil(a, "ERROR").find("owner") != std::string::npos);
        b.sendLine("SET wins=3");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS " + code + " stage=1 wins=3 mods=");
        // the old owner leaving no longer moves the lobby: Bia keeps it
        a.sendLine("LEAVE");
        CHECK(readUntil(b, "MEMBERS " + code + " Bia ") == "MEMBERS " + code + " Bia Bia:1");
    }

    // the owner removes a member (KICK <name>): the member is told (KICKED <code> <seconds>), the others see the new list, and the
    // member can't join that lobby again until the ban (cfg.kickBanMs) ends; only the owner may, and only before the match
    TEST(lobby_owner_kicks_a_member_who_cannot_rejoin_for_a_while)
    {
        ServerConfig cfg = testConfig();
        cfg.kickBanMs = 1500;
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a, b, c;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(hello(b, cfg.port) == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        CHECK(hello(c, cfg.port) == "WELCOME 1");
        c.sendLine("JOIN " + code + " Cai 2");
        CHECK(readUntil(c, "JOINED") == "JOINED " + code);
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Bia:1,Cai:2") == "MEMBERS " + code + " Ana Ana:3,Bia:1,Cai:2");

        b.sendLine("KICK Cai");
        CHECK(readUntil(b, "ERROR") == "ERROR only the lobby owner can remove a member");
        a.sendLine("KICK Ana");
        CHECK(readUntil(a, "ERROR") == "ERROR you can't remove yourself; leave instead");
        a.sendLine("KICK Zed");
        CHECK(readUntil(a, "ERROR") == "ERROR Zed is not in this lobby");

        a.sendLine("KICK Bia");
        CHECK(readUntil(b, "KICKED") == "KICKED " + code + " 2");
        CHECK(readUntil(a, "MEMBERS " + code + " Ana Ana:3,Cai:2") == "MEMBERS " + code + " Ana Ana:3,Cai:2");
        CHECK(readUntil(c, "MEMBERS " + code + " Ana Ana:3,Cai:2") == "MEMBERS " + code + " Ana Ana:3,Cai:2");
        // the kicked connection stays open and is out of the lobby: lobby commands are refused, and the lobby is closed to its name
        b.sendLine("CHAT hello");
        CHECK(readUntil(b, "ERROR") == "ERROR join a lobby first");
        b.sendLine("JOIN " + code + " Bia 1");
        // the seconds left of the 1.5 s ban, rounded up: 1 if the host took over half a second to get here
        const std::string refused = readUntil(b, "ERROR");
        CHECK(refused == "ERROR you were removed from this lobby; try again in 2 s" || refused == "ERROR you were removed from this lobby; try again in 1 s");
        // someone else is welcome meanwhile, and Bia can come back once the ban is over
        LineSocket d;
        CHECK(hello(d, cfg.port) == "WELCOME 1");
        d.sendLine("JOIN " + code + " Dee 4");
        CHECK(readUntil(d, "JOINED") == "JOINED " + code);
        std::this_thread::sleep_for(std::chrono::milliseconds(1700));
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
    }

    // once the match has started the lobby is closed to KICK and OWNER (the match owns its members)
    TEST(lobby_kick_is_refused_once_the_match_started)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        CHECK(ms.size() == 2u);
        if (ms.size() < 2)
            return;
        ms[0]->socket.sendLine("KICK Bia");
        CHECK(readUntil(ms[0]->socket, "ERROR") == "ERROR the match has started");
        ms[0]->socket.sendLine("OWNER Bia");
        CHECK(readUntil(ms[0]->socket, "ERROR") == "ERROR the match has started");
    }

    // HEALTH ... sw: a page that draws WebGL in software (graphics acceleration off) says so with its health, or alone before it has
    // any ("HEALTH sw"); the lobby relays it as a fifth field (name:fps:work_ms:hz:sw, "-" for numbers not measured yet), and the flag
    // leaves with the member. BRAVE is no command
    TEST(lobby_members_see_who_draws_in_software)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a, b, c;
        CHECK(hello(c, cfg.port) == "WELCOME 0");
        c.sendLine("BRAVE");
        CHECK(readUntil(c, "ERROR") == "ERROR unknown command: BRAVE");
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(hello(b, cfg.port) == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        for (const char *bad : {"HEALTH sw 60", "HEALTH 28 13 60 x", "HEALTH 28 13 60 sw sw", "HEALTH x"})
        {
            b.sendLine(bad);
            CHECK(readUntil(b, "ERROR") == "ERROR HEALTH <own fps> <work ms> <hz>: numbers in range");
        }
        b.sendLine("HEALTH sw");
        CHECK(readUntil(a, "HEALTH " + code + " ") == "HEALTH " + code + " Bia:-:-:-:sw");
        b.sendLine("HEALTH 5.3 40 60 sw");
        CHECK(readUntil(a, "HEALTH " + code + " Bia:5.3") == "HEALTH " + code + " Bia:5.3:40.0:60:sw");
        a.sendLine("HEALTH 60 4.5 60");
        CHECK(readUntil(b, "HEALTH " + code + " Ana:60.0:4.5:60,Bia") == "HEALTH " + code + " Ana:60.0:4.5:60,Bia:5.3:40.0:60:sw");
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT") == "LEFT " + code);
        b.sendLine("JOIN " + code + " Bia 1");   // back without saying it again: not listed
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        std::string line;
        for (int i = 0; i < 6 && line != "HEALTH " + code + " Ana:60.0:4.5:60"; ++i)   // lines sent before the LEAVE may still arrive
            line = readUntil(a, "HEALTH " + code + " ");
        CHECK(line == "HEALTH " + code + " Ana:60.0:4.5:60");
    }

    // HEALTH <own fps> <work ms> <hz>: a page tells the lobby how its device ran its last match; the lobby relays every member's
    // numbers each second with the pings (HEALTH <code> <name:fps:work_ms:hz,...>); a member that sent none is left out; bad numbers
    // are refused
    TEST(lobby_members_see_each_others_device_health)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a, b;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(hello(b, cfg.port) == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        for (const char *bad : {"HEALTH", "HEALTH 28 13", "HEALTH x 13 60", "HEALTH 28 -1 60", "HEALTH 28 13 0", "HEALTH 99999 13 60", "HEALTH nan 13 60"})
        {
            b.sendLine(bad);
            CHECK(readUntil(b, "ERROR") == "ERROR HEALTH <own fps> <work ms> <hz>: numbers in range");
        }
        b.sendLine("HEALTH 28.46 13.2 60");
        CHECK(readUntil(a, "HEALTH " + code + " ") == "HEALTH " + code + " Bia:28.5:13.2:60");
        a.sendLine("HEALTH 60 4.5 30");
        CHECK(readUntil(b, "HEALTH " + code + " Ana:60.0:4.5:30,Bia") == "HEALTH " + code + " Ana:60.0:4.5:30,Bia:28.5:13.2:60");
        // the numbers leave with the member: Bia back without sending any is not listed
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT") == "LEFT " + code);
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        std::string alone;
        for (int i = 0; i < 4 && alone != "HEALTH " + code + " Ana:60.0:4.5:30"; ++i)   // lines sent before the LEAVE may still arrive
            alone = readUntil(a, "HEALTH " + code + " ");
        CHECK(alone == "HEALTH " + code + " Ana:60.0:4.5:30");
    }

    // plain chat in a waiting lobby: everyone in it (the sender too) gets "CHAT <code> <name> <text>"; control characters are dropped,
    // the text is cut at proto::kMaxChatBytes, and a member can send only proto::kChatBurst lines per proto::kChatWindowMs
    TEST(lobby_chat_reaches_the_lobby_is_cleaned_and_rate_limited)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        wotm_net::WsLink b;
        std::string err;
        CHECK(b.connect(wsUrl(cfg, "/lobby"), 2000, err));
        b.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(b, "WELCOME") == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        a.sendLine("CHAT  hello \t there ");
        CHECK(readUntil(b, "CHAT ") == "CHAT " + code + " Ana hello  there");
        CHECK(readUntil(a, "CHAT ") == "CHAT " + code + " Ana hello  there");
        a.sendLine("CHAT " + std::string(p::kMaxChatBytes + 50, 'x'));
        CHECK(readUntil(b, "CHAT ") == "CHAT " + code + " Ana " + std::string(p::kMaxChatBytes, 'x'));
        a.sendLine("CHAT bad \xff\xfe bytes");   // not UTF-8: a browser would close its connection on it
        CHECK(readUntil(a, "ERROR").rfind("ERROR chat text is not valid text", 0) == 0);
        a.sendLine("CHAT caf\xc3\xa9");
        CHECK(readUntil(b, "CHAT ") == "CHAT " + code + " Ana caf\xc3\xa9");
        a.sendLine("CHAT    ");   // nothing to say: nothing sent, nothing counted
        for (int i = 0; i < p::kChatBurst; ++i)
            a.sendLine("CHAT burst");
        const std::string refused = readUntil(a, "ERROR");
        CHECK(refused.rfind("ERROR chat too fast", 0) == 0);
        LineSocket stranger;
        CHECK(hello(stranger, cfg.port) == "WELCOME 1");
        stranger.sendLine("CHAT hi");
        CHECK(readUntil(stranger, "ERROR").rfind("ERROR join a lobby first", 0) == 0);
    }

    TEST(lobby_chat_is_closed_once_the_match_starts)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ms[0]->socket.sendLine("CHAT too late");
        CHECK(readUntil(ms[0]->socket, "ERROR").rfind("ERROR chat is only open before the match", 0) == 0);
    }

    // ---- voice chat signaling (wotm_net_voice.hpp; the audio itself goes through the TURN relay, never through this server) ----

    TEST(voice_hmac_sha1_matches_the_reference_vectors)
    {
        const auto hex = [](const std::array<uint8_t, 20> &d) {
            std::string s;
            for (uint8_t b : d)
                s += "0123456789abcdef"[b >> 4], s += "0123456789abcdef"[b & 15];
            return s;
        };
        CHECK(hex(wotm_net::voice::hmacSha1("key", "The quick brown fox jumps over the lazy dog")) == "de7c9b85b8b78aa6bc8a7a36f70a90701c9db4d9");
        CHECK(hex(wotm_net::voice::hmacSha1(std::string(100, 'k'), "m")) == "014f08e9aabf7980d07a205a4c638743915ff915");   // a key longer than a block is hashed first
    }

    // coturn's shared-secret scheme (use-auth-secret): the user name is "<expiry unix time>:<id>" and the password is
    // base64(HMAC-SHA1(secret, user name)), so coturn checks it with the secret alone and refuses it after the expiry
    TEST(voice_turn_credential_follows_the_coturn_shared_secret_scheme)
    {
        const wotm_net::voice::TurnCredential c = wotm_net::voice::turnCredential("s3cret", 1700000000, "wotlane");
        CHECK(c.user == "1700000000:wotlane");
        CHECK(c.password == "SNN6KL4eTlBZEfLBXG8tb1kQ9Wc=");
    }

    TEST(voice_signal_kinds_and_payloads_are_checked)
    {
        namespace v = wotm_net::voice;
        for (const char *k : {"offer", "answer", "ice", "bye", "hear"})
            CHECK(v::validKind(k));
        CHECK(!v::validKind("OFFER") && !v::validKind("") && !v::validKind("turn"));
        CHECK(v::validPayload("eyJ0eXBlIjoib2ZmZXIifQ==") && v::validPayload("1"));
        CHECK(!v::validPayload("") && !v::validPayload("a b") && !v::validPayload("<script>") && !v::validPayload(std::string(v::kMaxPayload + 1, 'A')));
        CHECK(v::validPayload(std::string(v::kMaxPayload, 'A')));
    }

    // a burst for the handshake (offers and candidates to every member at once), then a steady rate
    TEST(voice_rate_bucket_allows_a_burst_then_a_steady_rate)
    {
        namespace v = wotm_net::voice;
        v::Bucket b;
        const auto t0 = std::chrono::steady_clock::now();
        int taken = 0;
        while (b.take(t0))
            ++taken;
        CHECK(taken == v::kBurst);
        CHECK(!b.take(t0 + std::chrono::milliseconds(100)));   // a fifth of a second's worth has not come back yet
        CHECK(b.take(t0 + std::chrono::milliseconds(1000 / v::kPerSecond + 1)));
        CHECK(!b.take(t0 + std::chrono::milliseconds(1000 / v::kPerSecond + 1)));
        int later = 0;
        while (b.take(t0 + std::chrono::seconds(60)))   // refills to the burst, never past it
            ++later;
        CHECK(later == v::kBurst);
    }

    ServerConfig voiceTestConfig()
    {
        ServerConfig c = wsTestConfig();
        c.turnSecret = "s3cret";
        c.turnUrls = "turn:127.0.0.1:3478?transport=udp,turn:127.0.0.1:3478?transport=tcp";
        c.turnTtlS = 600;
        return c;
    }

    // a member that joined lobby `code` as `name`
    void joinAs(LineSocket &s, uint16_t port, const std::string &code, const std::string &name, int monster)
    {
        CHECK(hello(s, port).rfind("WELCOME", 0) == 0);
        s.sendLine("JOIN " + code + " " + name + " " + std::to_string(monster));
        CHECK(readUntil(s, "JOINED") == "JOINED " + code);
    }

    // nothing starting with `prefix` arrives before the END of a LIST sent now (the server answers in order)
    bool nothingBefore(LineSocket &s, const std::string &prefix)
    {
        s.sendLine("LIST");
        std::string line;
        while (s.readLine(line, 3000))
        {
            if (line.rfind(prefix, 0) == 0)
                return false;
            if (line == "END")
                return true;
        }
        return false;
    }

    TEST(voice_is_refused_outside_a_lobby_and_without_a_relay)
    {
        ServerConfig plain = wsTestConfig();   // no TURN secret: voice would have to go peer to peer, which shows addresses
        RunningServer rs(plain);
        LineSocket a, stranger;
        CHECK(hello(a, plain.port) == "WELCOME 0");
        createLobby(a, "Lobby", "Ana", 3);
        a.sendLine("VOICE on");
        CHECK(readUntil(a, "ERROR") == "ERROR voice is not available on this server");
        CHECK(hello(stranger, plain.port) == "WELCOME 1");
        stranger.sendLine("VOICE on");
        CHECK(readUntil(stranger, "ERROR") == "ERROR voice: join a lobby first");
    }

    // a watcher never reaches the players: no voice for it (no credential, nothing relayed)
    TEST(voice_is_refused_to_a_watcher)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, w;
        hello(a, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(w, "") == "JOINED " + code);
        w.sendLine("VOICE on");
        CHECK(readUntil(w, "ERROR") == "ERROR voice: a watcher does not talk to the players; join to play");
        a.sendLine("VOICE on");
        CHECK(readUntil(a, "VOICE " + code + " turn ").size() > 0u);
    }

    TEST(voice_on_hands_out_a_short_lived_relay_credential)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        const auto before = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        a.sendLine("VOICE on");
        // VOICE <code> turn <ttl> <user> <password> <urls>
        const std::vector<std::string> w = p::words(readUntil(a, "VOICE " + code + " turn "));
        CHECK(w.size() == 7u);
        if (w.size() != 7u)
            return;
        CHECK(w[3] == "600");
        const size_t colon = w[4].find(':');
        CHECK(colon != std::string::npos);
        const long long expiry = std::atoll(w[4].substr(0, colon).c_str());
        CHECK(expiry >= before + 600 && expiry <= before + 602);
        CHECK(w[4].find("Ana") == std::string::npos);   // the relay's logs never learn a player's name
        CHECK(w[5] == wotm_net::voice::turnCredential("s3cret", expiry, w[4].substr(colon + 1)).password);
        CHECK(w[6] == cfg.turnUrls);
        a.sendLine("VOICE on");   // asking again gives a fresh credential (the page renews it before it expires)
        const std::vector<std::string> again = p::words(readUntil(a, "VOICE " + code + " turn "));
        CHECK(again.size() == 7u && again[4] != w[4]);
    }

    // who is in voice: a member turning it on hears of everyone already in it, and they hear of it; members who never turned voice on
    // (a native client, an older page) get no VOICE line at all
    TEST(voice_members_learn_who_is_in_voice_and_others_hear_nothing)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        joinAs(c, cfg.port, code, "Caio", 2);
        a.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " turn ").empty());
        b.sendLine("VOICE on");
        CHECK(readUntil(b, "VOICE " + code + " on ") == "VOICE " + code + " on Ana");
        CHECK(readUntil(a, "VOICE " + code + " on ") == "VOICE " + code + " on Bia");
        CHECK(nothingBefore(c, "VOICE"));
        b.sendLine("VOICE off");
        CHECK(readUntil(a, "VOICE " + code + " off ") == "VOICE " + code + " off Bia");
        CHECK(nothingBefore(c, "VOICE"));
    }

    TEST(voice_signals_reach_only_the_named_member_in_voice)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        joinAs(c, cfg.port, code, "Caio", 2);
        a.sendLine("VOICE on");
        b.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " on Bia").empty());
        b.sendLine("VOICE to Ana offer eyJ0eXBlIjoib2ZmZXIifQ==");
        CHECK(readUntil(a, "VOICE " + code + " from ") == "VOICE " + code + " from Bia offer eyJ0eXBlIjoib2ZmZXIifQ==");
        CHECK(nothingBefore(c, "VOICE"));
        CHECK(nothingBefore(b, "VOICE " + code + " from"));   // not echoed to the sender
        b.sendLine("VOICE to Ana shout aGk=");
        CHECK(readUntil(b, "ERROR") == "ERROR voice: unknown signal");
        b.sendLine("VOICE to Ana ice not*base64");
        CHECK(readUntil(b, "ERROR") == "ERROR voice: signal too long or not base64");
        b.sendLine("VOICE to Ana ice " + std::string(wotm_net::voice::kMaxPayload + 4, 'A'));
        CHECK(readUntil(b, "ERROR") == "ERROR voice: signal too long or not base64");
        // a member that is not in voice (or not in the lobby): the sender hears it is off, so it tears that link down
        b.sendLine("VOICE to Caio offer aGk=");
        CHECK(readUntil(b, "VOICE " + code + " off ") == "VOICE " + code + " off Caio");
        b.sendLine("VOICE to Nobody offer aGk=");
        CHECK(readUntil(b, "VOICE " + code + " off ") == "VOICE " + code + " off Nobody");
        c.sendLine("VOICE to Ana offer aGk=");   // a member not in voice can't signal anyone
        CHECK(readUntil(c, "ERROR") == "ERROR voice: turn voice on first");
    }

    TEST(voice_signaling_is_rate_limited_per_member)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        a.sendLine("VOICE on");
        b.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " on Bia").empty());
        for (int i = 0; i < wotm_net::voice::kBurst + 3; ++i)
            b.sendLine("VOICE to Ana ice aGk=");
        CHECK(readUntil(b, "ERROR") == "ERROR voice: signaling too fast");
        int relayed = 0;
        while (!readUntil(a, "VOICE " + code + " from Bia", 500).empty())
            ++relayed;
        CHECK(relayed >= wotm_net::voice::kBurst - 1 && relayed <= wotm_net::voice::kBurst);   // its VOICE on took one; a token may come back while the burst is read
    }

    // VOICE on and off tell everyone in voice, and on mints a relay credential: both come out of the same bucket, so toggling can't
    // flood the lobby or mint credentials faster than signals
    TEST(voice_on_and_off_are_rate_limited_too)
    {
        ServerConfig cfg = voiceTestConfig();
        cfg.voiceMintsPerConnection = cfg.voiceMintsPerAddress = 1000;   // the signal bucket, not the mint caps, is what this checks
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        a.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " turn ").empty());
        for (int i = 0; i < wotm_net::voice::kBurst + 2; ++i)
            b.sendLine(i % 2 ? "VOICE off" : "VOICE on");
        CHECK(readUntil(b, "ERROR") == "ERROR voice: signaling too fast");
        int told = 0;
        while (!readUntil(a, "VOICE " + code + " o", 500).empty())
            ++told;
        CHECK(told <= wotm_net::voice::kBurst);
    }

    // voice follows the lobby: leaving, being removed or losing the connection ends it, and the others hear so
    TEST(voice_ends_with_the_lobby_membership)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        joinAs(c, cfg.port, code, "Caio", 2);
        for (LineSocket *s : {&a, &b, &c})
            s->sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " on Caio").empty());
        b.sendLine("LEAVE");
        CHECK(readUntil(a, "VOICE " + code + " off ") == "VOICE " + code + " off Bia");
        a.sendLine("KICK Caio");
        CHECK(readUntil(a, "VOICE " + code + " off ") == "VOICE " + code + " off Caio");
        joinAs(b, cfg.port, code, "Bia", 1);   // back in the lobby, out of voice until it says so again
        CHECK(nothingBefore(a, "VOICE"));
        b.sendLine("VOICE on");
        CHECK(readUntil(a, "VOICE " + code + " on ") == "VOICE " + code + " on Bia");
        b.close();
        CHECK(readUntil(a, "VOICE " + code + " off ") == "VOICE " + code + " off Bia");
    }

    // the key a client address's mint cap counts under: IPv4 as it is, IPv6 by its /64 (one home network)
    TEST(voice_address_key_groups_an_ipv6_home_network)
    {
        namespace v = wotm_net::voice;
        CHECK(v::addressKey("203.0.113.9") == "203.0.113.9");
        CHECK(v::addressKey("2001:db8:1:2:aaaa:bbbb:cccc:dddd") == "2001:db8:1:2::/64");
        CHECK(v::addressKey("2001:db8:1:2::9") == "2001:db8:1:2::/64");
        CHECK(v::addressKey("2001:db8::9") == "2001:db8:0:0::/64");
        CHECK(v::addressKey("") == "");
    }

    // every VOICE on mints a credential coturn takes until it expires (it cannot be revoked), each good for user-quota allocations: a
    // connection and a client address may mint only so many per credential lifetime, so one visitor cannot take the relay's quota
    TEST(voice_credential_mints_are_capped_per_connection_and_address)
    {
        ServerConfig cfg = voiceTestConfig();
        cfg.voiceMintsPerConnection = 2;
        cfg.voiceMintsPerAddress = 3;
        cfg.turnTtlS = 1;   // the window is a credential's life
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        a.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " turn ").empty());
        a.sendLine("VOICE on");   // a renewal: the connection's second
        CHECK(!readUntil(a, "VOICE " + code + " turn ").empty());
        a.sendLine("VOICE on");
        CHECK(readUntil(a, "ERROR") == "ERROR voice: too many voice credentials, try again later");
        b.sendLine("VOICE on");   // the address's third (both connect from 127.0.0.1)
        CHECK(!readUntil(b, "VOICE " + code + " turn ").empty());
        b.sendLine("VOICE on");
        CHECK(readUntil(b, "ERROR") == "ERROR voice: too many voice credentials, try again later");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));   // the window has passed
        a.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " turn ").empty());
    }

    // voice is not in lockstep: it keeps working once the match starts (unlike the text chat), over the lobby connection
    TEST(voice_keeps_working_during_the_match)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        const std::string code = ms[0]->match.count("lobby") ? ms[0]->match.at("lobby") : "";
        CHECK(code.size() == 4u);
        ms[0]->socket.sendLine("VOICE on");
        ms[1]->socket.sendLine("VOICE on");
        CHECK(readUntil(ms[0]->socket, "VOICE " + code + " on ") == "VOICE " + code + " on Bia");
        ms[0]->socket.sendLine("VOICE to Bia answer aGk=");
        CHECK(readUntil(ms[1]->socket, "VOICE " + code + " from ") == "VOICE " + code + " from Ana answer aGk=");
    }

    // the owner of a private lobby can turn voice off for everyone in it (SET voice=0) and on again; SETTINGS says voice=0 only while
    // it is off, so the line is unchanged for lobbies that never touch it
    TEST(voice_can_be_turned_off_for_a_lobby_by_its_owner)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        joinAs(b, cfg.port, code, "Bia", 1);
        a.sendLine("VOICE on");
        b.sendLine("VOICE on");
        CHECK(!readUntil(a, "VOICE " + code + " on Bia").empty());
        b.sendLine("SET voice=0");
        CHECK(readUntil(b, "ERROR").rfind("ERROR only the lobby owner", 0) == 0);
        a.sendLine("SET voice=2");
        CHECK(readUntil(a, "ERROR") == "ERROR voice= takes 0 (off for the lobby) or 1 (on)");
        a.sendLine("SET voice=0");
        CHECK(readUntil(b, "SETTINGS ") == "SETTINGS " + code + " stage=1 wins=0 mods= voice=0");
        CHECK(readUntil(a, "SETTINGS ") == "SETTINGS " + code + " stage=1 wins=0 mods= voice=0");
        b.sendLine("VOICE to Ana offer aGk=");   // out of voice
        CHECK(readUntil(b, "ERROR") == "ERROR voice: turn voice on first");
        b.sendLine("VOICE on");
        CHECK(readUntil(b, "ERROR") == "ERROR voice is off in this lobby");
        LineSocket c;   // a joiner learns it from its first SETTINGS
        joinAs(c, cfg.port, code, "Caio", 2);
        a.sendLine("SET voice=1");
        CHECK(readUntil(b, "SETTINGS ") == "SETTINGS " + code + " stage=1 wins=0 mods=");
        b.sendLine("VOICE on");
        CHECK(!readUntil(b, "VOICE " + code + " turn ").empty());
    }

    TEST(voice_off_for_a_lobby_shows_in_a_joiners_settings)
    {
        ServerConfig cfg = voiceTestConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        a.sendLine("SET voice=0");
        CHECK(!readUntil(a, "SETTINGS " + code + " stage=1 wins=0 mods= voice=0").empty());
        CHECK(hello(b, cfg.port).rfind("WELCOME", 0) == 0);
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "SETTINGS ") == "SETTINGS " + code + " stage=1 wins=0 mods= voice=0");
    }

    TEST(ws_match_clients_share_every_frame_of_input)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        ca.host = cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        CHECK(a.localPlayer() == 0 && b.localPlayer() == 1 && a.delay() == b.delay());
        exchange(a, b, 300);
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
    }

    // a browser can't time the server's WebSocket pings itself: the server tells every player the round trip it measures (Rtt), which is
    // what the client reports from then on (the page's ping and the in-game ping)
    TEST(ws_match_client_learns_its_round_trip_from_the_server)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.paceMs = 20;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        ca.host = cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        rs.server.setTestRtt(150);
        for (int i = 0; i < 200 && (a.rttMs() < 150u || b.rttMs() < 150u); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(a.rttMs() >= 150u && b.rttMs() >= 150u);
    }

    // a browser and a native client in the same match: the server relays between ENet and WebSocket
    TEST(ws_match_mixes_enet_and_websocket_clients)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        exchange(a, b, 300);
    }

    // the test's packet loss is an ENet thing: a WebSocket loses nothing, and the server sends it each input once
    TEST(ws_match_survives_the_servers_test_packet_loss)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.dropInputPercent = 30;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        exchange(a, b, 200);
    }

    // a malformed frame (unmasked, from a client) closes that connection only; the server and its other clients carry on
    TEST(ws_bad_frame_closes_only_that_client)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        LineSocket raw;
        CHECK(raw.connect("127.0.0.1", cfg.wsPort, 2000));
        const std::string req = wotm_net::ws::handshakeRequest("127.0.0.1", "/lobby", "dGhlIHNhbXBsZSBub25jZQ==");
        raw.sendBytes(req.data(), req.size());
        const std::vector<uint8_t> bad = wotm_net::ws::encode(wotm_net::ws::kText, reinterpret_cast<const uint8_t *>("LIST"), 4, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        raw.sendBytes(bad.data(), bad.size());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        bool closed = false;
        while (!closed && std::chrono::steady_clock::now() < until)
        {
            closed = !raw.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(closed);
        wotm_net::WsLink good;
        std::string err;
        CHECK(good.connect(wsUrl(cfg, "/lobby"), 2000, err));
        good.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(good, "WELCOME") == "WELCOME 0");
    }

    // a server-side link says why it closed (the server logs it with the player's name): the page's close frame and its code, a
    // malformed frame, or a connection that ended without a close frame
    TEST(ws_link_says_why_it_closed)
    {
        const auto closedWhy = [](const std::vector<uint8_t> &sendAfterHandshake, bool hangUp) {
            wotm_net::Listener listener;
            const uint16_t port = freePort();
            CHECK(listener.listen(port, "127.0.0.1"));
            LineSocket raw;
            CHECK(raw.connect("127.0.0.1", port, 2000));
            const std::string req = wotm_net::ws::handshakeRequest("127.0.0.1", "/match", "dGhlIHNhbXBsZSBub25jZQ==");
            raw.sendBytes(req.data(), req.size());
            LineSocket accepted;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!listener.accept(accepted) && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            wotm_net::WsLink link(std::move(accepted));
            while (!link.ready() && link.pump() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(link.ready() && link.closeWhy().empty());
            if (!sendAfterHandshake.empty())
                raw.sendBytes(sendAfterHandshake.data(), sendAfterHandshake.size());
            if (hangUp)
                raw.close();
            while (link.pump() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return link.closeWhy();
        };
        const uint8_t goingAway[2] = {0x03, 0xE9};   // 1001: the page went away (navigation, tab closed)
        CHECK(closedWhy(wotm_net::ws::encode(wotm_net::ws::kClose, goingAway, 2, true), false) == "the page closed it (code 1001)");
        CHECK(closedWhy(wotm_net::ws::encode(wotm_net::ws::kClose, nullptr, 0, true), false) == "the page closed it (no code)");
        CHECK(closedWhy(wotm_net::ws::encode(wotm_net::ws::kText, reinterpret_cast<const uint8_t *>("x"), 1, false), false) == "a malformed frame");
        CHECK(closedWhy({}, true) == "the connection ended without a close frame");
    }

    // idle (wotm_server then waits Server::kIdleWaitMs between ticks instead of kBusyWaitMs) only while nobody is connected: a
    // native lobby connection, a browser's WebSocket (handshake pending or done) and an ENet peer each keep the server busy, and it
    // is idle again once they have gone
    TEST(server_is_idle_only_while_nobody_is_connected)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.log = false;
        Server server(cfg);
        std::string err;
        CHECK(server.start(err));
        auto pollFor = [&server](int ms) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < until)
                server.poll(1);
        };
        pollFor(50);
        CHECK(server.idle());
        {
            LineSocket lobby;
            CHECK(lobby.connect("127.0.0.1", cfg.port, 2000));
            pollFor(100);
            CHECK(!server.idle());
        }
        pollFor(200);
        CHECK(server.idle());
        {
            LineSocket browser;
            CHECK(browser.connect("127.0.0.1", cfg.wsPort, 2000));
            pollFor(100);
            CHECK(!server.idle());   // handshake not sent yet
            const std::string req = wotm_net::ws::handshakeRequest("127.0.0.1", "/lobby", "dGhlIHNhbXBsZSBub25jZQ==");
            browser.sendBytes(req.data(), req.size());
            pollFor(100);
            CHECK(!server.idle());   // a browser in the lobby
        }
        pollFor(200);
        CHECK(server.idle());
        {
            ENetHost *client = enet_host_create(nullptr, 1, 2, 0, 0);
            CHECK(client != nullptr);
            ENetAddress addr{};
            enet_address_set_host(&addr, "127.0.0.1");
            addr.port = cfg.port;
            ENetPeer *peer = client ? enet_host_connect(client, &addr, 2, 0) : nullptr;
            CHECK(peer != nullptr);
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            bool connected = false;
            ENetEvent ev;
            while (!connected && std::chrono::steady_clock::now() < until)
            {
                server.poll(1);
                while (client && enet_host_service(client, &ev, 0) > 0)
                    connected = connected || ev.type == ENET_EVENT_TYPE_CONNECT;
            }
            CHECK(connected);
            pollFor(50);
            CHECK(!server.idle());
            if (peer)
                enet_peer_disconnect_now(peer, 0);
            if (client)
            {
                enet_host_flush(client);
                enet_host_destroy(client);
            }
        }
        pollFor(300);
        CHECK(server.idle());
    }

    // a player who arrives while the server sits in an idle wait is answered at once, not when the wait would have ended
    // (an idle wait of 1 s here, so that a wait that ignored the sockets would show as hundreds of ms on any machine)
    TEST(idle_wait_wakes_on_a_new_connection)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg, Server::kBusyWaitMs, 1000);
        int worst = 0;
        for (int i = 0; i < 3; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));   // well inside an idle wait
            const auto t0 = std::chrono::steady_clock::now();
            LineSocket a;
            CHECK(hello(a, cfg.port) == "WELCOME 0");
            worst = std::max(worst, static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
        }
        CHECK(worst < 250);
    }

    // a match waiting for its players keeps the server busy (its join timeout and start ticks) even with no connection at all: here
    // both players' pages went away (ghosts) before reaching the match
    TEST(server_is_busy_while_a_match_waits_with_nobody_connected)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        {
            auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1}, 1, "b1", 0, {"rejoin=1", "rejoin=1"});
            CHECK(ms.size() == 2u && !ms[0]->match.empty());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));   // the server sees both lobby connections close
        rs.halt();
        CHECK(!rs.server.idle());
    }

    // the timers that run while the server is idle still fire, paced as wotm_server paces it: a lobby left only by a ghost lingers
    // for lingerMs, then closes
    TEST(idle_pacing_still_expires_a_lingering_lobby)
    {
        ServerConfig cfg = testConfig();
        cfg.lingerMs = 500;
        RunningServer rs(cfg, RunningServer::kServerPace);
        std::string code;
        {
            LineSocket a;
            hello(a, cfg.port, "b1", "rejoin=1");
            code = createLobby(a, "Lobby", "Ana", 3);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(lobbyState(cfg.port, code) == "lingering");
        std::this_thread::sleep_for(std::chrono::milliseconds(700));   // lingerMs + kIdleWaitMs + margin
        CHECK(lobbyState(cfg.port, code) == "gone");
    }

    // a browser whose traffic was held up (a stalled tab, a network that stopped and came back) sends everything it queued at once:
    // hundreds of KB of small input messages in one go must not cost it the connection
    TEST(ws_burst_of_queued_messages_keeps_the_connection)
    {
        using namespace wotm_net::ws;
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        LineSocket raw;
        CHECK(raw.connect("127.0.0.1", cfg.wsPort, 2000));
        const std::string req = handshakeRequest("127.0.0.1", "/match", "dGhlIHNhbXBsZSBub25jZQ==");
        raw.sendBytes(req.data(), req.size());
        auto frame = [](uint8_t channel, const std::vector<uint8_t> &body) {
            std::vector<uint8_t> packet{channel};
            packet.insert(packet.end(), body.begin(), body.end());
            return encode(kBinary, packet.data(), packet.size(), true);
        };
        // about a minute of an 8-player client's input messages (acks for every player, a few frames of its own), then its Join
        p::Input in;
        in.acks.assign(8, 300u);
        in.own.player = 7, in.own.first = 300, in.own.states.assign(2, PadState{});
        const std::vector<uint8_t> one = frame(p::kInputs, p::encode(in));
        std::vector<uint8_t> burst;
        while (burst.size() < 256u * 1024u)
            burst.insert(burst.end(), one.begin(), one.end());
        p::Join j;
        j.token = ms[0]->match["token"], j.buildId = "b1", j.configHash = "cfg", j.name = "Ana";
        const std::vector<uint8_t> join = frame(p::kControl, p::encode(j));
        burst.insert(burst.end(), join.begin(), join.end());
        CHECK(raw.sendBytes(burst.data(), burst.size()));
        std::string head;
        FrameParser parser(false);
        bool welcomed = false, alive = true;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (alive && !welcomed && std::chrono::steady_clock::now() < until)
        {
            alive = raw.pump();
            const std::string bytes = raw.takeReceived();
            if (head.find("\r\n\r\n") == std::string::npos)
            {
                head += bytes;
                const size_t end = head.find("\r\n\r\n");
                if (end != std::string::npos)
                    parser.feed(reinterpret_cast<const uint8_t *>(head.data()) + end + 4, head.size() - end - 4);
            }
            else
                parser.feed(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
            Frame f;
            while (parser.next(f) == FrameParser::Result::Ok)
                welcomed = welcomed || (f.opcode == kBinary && f.payload.size() > 1 &&
                                        p::typeOf(std::vector<uint8_t>(f.payload.begin() + 1, f.payload.end())) == p::Type::Welcome);
            raw.waitReadable(10);
        }
        CHECK(welcomed);
    }

    // a browser whose network stopped: over a WebSocket (reliable and ordered) the server sends it each input once, not again every
    // tick while it doesn't answer, so a long outage neither fills the connection's buffers (the server would block on it, then drop the
    // player) nor leaves the player a minute of repeats to chew through when it comes back. Only the server's pings keep going.
    TEST(ws_silent_player_is_not_sent_repeats)
    {
        using namespace wotm_net::ws;
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        const std::vector<std::string> names = {"P1", "P2", "P3", "P4", "P5", "P6", "P7", "P8"};
        auto ms = formMatch(cfg.port, names, {3, 1, 2, 5, 4, 7, 8, 9});
        std::vector<std::unique_ptr<MatchClient>> cs;
        std::string err;
        for (size_t i = 0; i + 1 < ms.size(); ++i)
        {
            cs.push_back(std::make_unique<MatchClient>());
            CHECK(cs.back()->start(clientFor(cfg.port, *ms[i]), err));
        }
        LineSocket raw;
        CHECK(raw.connect("127.0.0.1", cfg.wsPort, 2000));
        const std::string req = handshakeRequest("127.0.0.1", "/match", "dGhlIHNhbXBsZSBub25jZQ==");
        raw.sendBytes(req.data(), req.size());
        p::Join j;
        j.token = ms[7]->match["token"], j.buildId = "b1", j.configHash = "cfg", j.name = "P8";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        const std::vector<uint8_t> join = encode(kBinary, packet.data(), packet.size(), true);
        raw.sendBytes(join.data(), join.size());
        bool started = true;
        for (auto &c : cs)
            started = started && waitStartedRunning(*c, 5000);
        CHECK(started);
        if (!started)
            return;
        // the seven play a second ahead; P8 never answers, so they end up waiting for it
        const uint32_t d = cs[0]->delay();
        for (uint32_t f = 0; f < 30; ++f)
            for (auto &c : cs)
                c->pushLocal(f + d, pressed(1));
        // what reaches P8: the bytes, and per player the first frame it doesn't have yet (from the Inputs it decodes)
        std::string head;
        FrameParser parser(false);
        std::vector<uint32_t> have(8, 0u);
        auto drain = [&] {
            size_t total = 0;
            for (bool alive = true; alive;)
            {
                alive = raw.pump();
                const std::string bytes = raw.takeReceived();
                total += bytes.size();
                if (bytes.empty())
                    break;
                if (head.find("\r\n\r\n") == std::string::npos)
                {
                    head += bytes;
                    const size_t end = head.find("\r\n\r\n");
                    if (end != std::string::npos)
                        parser.feed(reinterpret_cast<const uint8_t *>(head.data()) + end + 4, head.size() - end - 4);
                }
                else
                    parser.feed(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
                Frame f;
                p::Inputs got;
                while (parser.next(f) == FrameParser::Result::Ok)
                    if (f.opcode == kBinary && f.payload.size() > 1 && p::decode(std::vector<uint8_t>(f.payload.begin() + 1, f.payload.end()), got))
                        for (const p::InputRun &r : got.runs)
                            if (r.first <= have[r.player])
                                have[r.player] = std::max(have[r.player], r.first + static_cast<uint32_t>(r.states.size()));
            }
            return total;
        };
        // every frame of the seven reaches it
        auto complete = [&] {
            for (size_t q = 0; q < 7; ++q)
                if (have[q] < d + 30)
                    return false;
            return true;
        };
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!complete() && std::chrono::steady_clock::now() < until)
        {
            drain();
            raw.waitReadable(10);
        }
        CHECK(complete());
        // and nothing more while it stays silent
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        drain();
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const size_t silent = drain();
        CHECK(silent < 1024u);   // 2 s of pings (20 of 10 bytes)
        CHECK(raw.open());
    }

    // a lobby connection that sends 64 KB without ending a line is dropped
    TEST(lobby_line_without_end_closes_the_connection)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket s;
        CHECK(hello(s, cfg.port) == "WELCOME 0");
        const std::string junk(70000, 'a');
        s.sendBytes(junk.data(), junk.size());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        bool closed = false;
        while (!closed && std::chrono::steady_clock::now() < until)
        {
            closed = !s.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(closed);
    }

    TEST(ws_unknown_path_is_refused)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        wotm_net::WsLink w;
        std::string err;
        const bool connected = w.connect(wsUrl(cfg, "/other"), 2000, err);
        bool alive = connected;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (alive && std::chrono::steady_clock::now() < until)
        {
            alive = w.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(!alive);
    }

    // one connection holds one player: a second Join (another member's token) is refused and the connection closed, so the slot
    // stays free for its owner and no slot is left pointing at a connection that went away
    TEST(ws_match_connection_cannot_take_two_slots)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        wotm_net::WsLink w;
        std::string err;
        CHECK(w.connect(wsUrl(cfg, "/match"), 2000, err));
        auto joinPacket = [&](const std::string &token) {
            p::Join j;
            j.token = token, j.buildId = "b1", j.configHash = "cfg", j.name = "x";
            std::vector<uint8_t> packet{p::kControl};
            const std::vector<uint8_t> body = p::encode(j);
            packet.insert(packet.end(), body.begin(), body.end());
            return packet;
        };
        w.sendPacket(joinPacket(ms[0]->match["token"]));
        w.sendPacket(joinPacket(ms[1]->match["token"]));
        std::vector<p::Type> got;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        bool alive = true;
        while (alive && got.size() < 2 && std::chrono::steady_clock::now() < until)
        {
            alive = w.pump();
            std::vector<uint8_t> packet;
            while (w.nextPacket(packet))
                if (packet.size() > 1)
                    got.push_back(p::typeOf(std::vector<uint8_t>(packet.begin() + 1, packet.end())));
            w.waitReadable(10);
        }
        CHECK(got.size() == 2u && got[0] == p::Type::Welcome && got[1] == p::Type::Reject);
        w.close();
        // Bia's slot is still free: her own client gets in, and the match starts once both are there
        MatchClient b;
        ClientConfig cb = clientFor(cfg.port, *ms[1]);
        CHECK(b.start(cb, err));
        const auto joined = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (b.status() == Status::Connecting && std::chrono::steady_clock::now() < joined)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(b.status() == Status::Waiting);
    }

    // Issue #437: WsLink::closeGracefully sends WS Close and TCP FIN (shutdownWrite), draining any in-flight peer data (such as a Pong)
    // until peer EOF instead of calling closesocket() with unread bytes (which sends TCP RST on Windows and discards the unread Reject).
    TEST(ws_close_gracefully_drains_peer_bytes_without_reset_and_delivers_reject)
    {
        wotm_net::Listener listener;
        const uint16_t port = freePort();
        CHECK(listener.listen(port, "127.0.0.1"));
        wotm_net::WsLink client;
        std::unique_ptr<wotm_net::WsLink> server;
        std::thread acceptThread([&] {
            for (int i = 0; i < 200 && !server; ++i)
            {
                wotm_net::LineSocket s;
                if (listener.accept(s))
                {
                    server = std::make_unique<wotm_net::WsLink>(std::move(s));
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            for (int i = 0; i < 200 && server && !server->ready(); ++i)
            {
                server->pump();
                server->waitReadable(10);
            }
        });
        std::string err;
        CHECK(client.connect("ws://127.0.0.1:" + std::to_string(port) + "/match", 2000, err));
        acceptThread.join();
        CHECK(server && server->ready());

        // Server sends Reject and initiates graceful half-close while client writes extra data before reading
        const std::vector<uint8_t> rejectPkt{p::kControl, 0xAA, 0xBB, 0xCC};
        CHECK(server->sendPacket(rejectPkt));
        server->closeGracefully();
        CHECK(server->closing() && server->open());

        // Client sends in-flight bytes (simulating a Pong arriving after server's last read); server drains them without RST
        CHECK(client.sendPacket({p::kControl, 0x11, 0x22}));
        CHECK(client.sendPacket({p::kControl, 0x33, 0x44}));
        for (int i = 0; i < 10; ++i)
        {
            CHECK(server->pump());
            std::vector<uint8_t> ignored;
            CHECK(!server->nextPacket(ignored));   // packets received after closeGracefully are drained and ignored
            server->waitReadable(5);
        }
        // Now client reads: must receive rejectPkt cleanly and then Close (no RST)
        std::vector<std::vector<uint8_t>> got;
        bool alive = true;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (alive && std::chrono::steady_clock::now() < until)
        {
            alive = client.pump();
            std::vector<uint8_t> pkt;
            while (client.nextPacket(pkt))
                got.push_back(pkt);
            if (alive)
                client.waitReadable(10);
        }
        CHECK(got.size() == 1u && got[0] == rejectPkt);
        CHECK(!alive && !client.open());
        // Once client closed, server sees clean EOF and closes its socket
        const auto closeUntil = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (server->open() && std::chrono::steady_clock::now() < closeUntil)
        {
            if (!server->pump())
                break;
            server->waitReadable(10);
        }
        CHECK(!server->open());
    }

    // Issue #437: Server::refuse gracefully drains a refused WebSocket peer without TCP RST when the client has in-flight bytes
    // (such as a Pong), detaches the match slot immediately, and evicts a non-closing peer after wsCloseGraceMs.
    TEST(ws_refuse_drains_in_flight_pong_without_reset_and_frees_slot_immediately)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.wsCloseGraceMs = 200;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        auto joinPacket = [&](const std::string &token) {
            p::Join j;
            j.token = token, j.buildId = "b1", j.configHash = "cfg", j.name = "x";
            std::vector<uint8_t> packet{p::kControl};
            const std::vector<uint8_t> body = p::encode(j);
            packet.insert(packet.end(), body.begin(), body.end());
            return packet;
        };

        // 1. Refused peer sends in-flight bytes right after the duplicate Join and waits 60 ms before reading: must still receive Welcome + Reject
        {
            wotm_net::WsLink w;
            std::string err;
            CHECK(w.connect(wsUrl(cfg, "/match"), 2000, err));
            CHECK(w.sendPacket(joinPacket(ms[0]->match["token"])));
            CHECK(w.sendPacket(joinPacket(ms[1]->match["token"])));
            // Let server process Refuse and send Reject + Close + SHUT_WR while client sends extra bytes before reading
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            CHECK(w.sendPacket({p::kControl, 0x55}));
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            // Without graceful half-close, sending into a closed socket triggers TCP RST (next send fails or recv gets ECONNRESET)
            CHECK(w.sendPacket({p::kControl, 0x66}));

            std::vector<p::Type> got;
            bool alive = true;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (alive && got.size() < 2 && std::chrono::steady_clock::now() < until)
            {
                alive = w.pump();
                std::vector<uint8_t> packet;
                while (w.nextPacket(packet))
                    if (packet.size() > 1)
                        got.push_back(p::typeOf(std::vector<uint8_t>(packet.begin() + 1, packet.end())));
                if (alive)
                    w.waitReadable(10);
            }
            CHECK(got.size() == 2u && got[0] == p::Type::Welcome && got[1] == p::Type::Reject);
            w.close();
        }

        // 2. Hostile refused peer that never closes its socket is still evicted after wsCloseGraceMs, while Bia's slot works immediately
        {
            wotm_net::WsLink stale;
            std::string err;
            CHECK(stale.connect(wsUrl(cfg, "/match"), 2000, err));
            CHECK(stale.sendPacket(joinPacket("bad-token-that-is-refused")));
            // Wait past wsCloseGraceMs (200 ms) without reading on stale, then verify server closed it
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            bool alive = true;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (alive && std::chrono::steady_clock::now() < until)
            {
                alive = stale.pump();
                if (alive)
                    stale.waitReadable(10);
            }
            CHECK(!alive);
        }

        // Bia's slot stayed free for her real client
        MatchClient b;
        std::string err;
        ClientConfig cb = clientFor(cfg.port, *ms[1]);
        CHECK(b.start(cb, err));
        const auto joined = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (b.status() == Status::Connecting && std::chrono::steady_clock::now() < joined)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(b.status() == Status::Waiting);
    }

    // The page's match socket retries once on the other path when its first socket does not open in time (web/server_path.js
    // MatchSocket): the abandoned socket may still have reached the server, but it never sent a Join (the game sends it only on the socket
    // that opened). Such a socket holds no seat, so the retry is the same member; a second Join with a token already in the match is refused
    TEST(ws_match_socket_dropped_before_its_join_leaves_the_seat_to_the_retry)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        std::string err;
        {
            wotm_net::WsLink abandoned;   // Bia's first path: it opened on the server's side, the page gave up on it before its Join
            CHECK(abandoned.connect(wsUrl(cfg, "/match"), 2000, err));
            abandoned.pump();
            abandoned.close();
        }
        MatchClient a, b;
        ClientConfig cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        CHECK(a.status() == Status::Running && b.status() == Status::Running);
        // the same member joining again on another socket gets no second seat
        wotm_net::WsLink again;
        CHECK(again.connect(wsUrl(cfg, "/match"), 2000, err));
        p::Join j;
        j.token = ms[1]->match["token"], j.buildId = "b1", j.configHash = "cfg", j.name = "Bia";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        again.sendPacket(packet);
        std::string refused;   // the Reject's reason
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2); refused.empty() && std::chrono::steady_clock::now() < until;)
        {
            again.pump();
            std::vector<uint8_t> in;
            while (again.nextPacket(in))
            {
                const std::vector<uint8_t> msg(in.begin() + std::min<size_t>(1, in.size()), in.end());
                p::Reject r;
                if (in.size() > 1 && p::typeOf(msg) == p::Type::Reject && p::decode(msg, r))
                    refused = r.reason;
            }
            again.waitReadable(10);
        }
        CHECK(refused == "token already used");   // the same member, not another refusal (a bad build, a full fight)
        CHECK(b.status() == Status::Running);
    }

    TEST(ws_match_client_is_lost_when_the_server_stops)
    {
        ServerConfig cfg = wsTestConfig();
        auto rs = std::make_unique<RunningServer>(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]);
        ca.host = wsUrl(cfg, "/match");
        MatchClient a;
        std::string err;
        CHECK(a.start(ca, err));
        const auto joined = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (a.status() == Status::Connecting && std::chrono::steady_clock::now() < joined)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(a.status() == Status::Waiting);
        rs.reset();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (a.status() != Status::Lost && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(a.status() == Status::Lost);
    }

    // ---- diagnostics: DIAG lines from the pages, the server's own per-player view, the per-match files ----

    namespace fs = std::filesystem;
    namespace diag = wotm_net::diag;

    fs::path tempDir(const std::string &tag)
    {
        const fs::path dir = fs::temp_directory_path() / ("wotm_net_test_" + tag + "_" + std::to_string(freePort()));
        fs::remove_all(dir);
        fs::create_directories(dir);
        return dir;
    }

    std::string readFile(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    // everything the server wrote under `dir`, files in name order
    std::string readDiagDir(const fs::path &dir)
    {
        std::vector<fs::path> files;
        for (const auto &e : fs::directory_iterator(dir))
            files.push_back(e.path());
        std::sort(files.begin(), files.end());
        std::string all;
        for (const fs::path &f : files)
            all += readFile(f);
        return all;
    }

    // waits (up to 3 s) until what the server wrote under `dir` contains `text`; returns it all
    std::string waitForDiag(const fs::path &dir, const std::string &text)
    {
        std::string all;
        for (int i = 0; i < 300; ++i)
        {
            all = readDiagDir(dir);
            if (all.find(text) != std::string::npos)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return all;
    }

    size_t countOf(const std::string &haystack, const std::string &needle)
    {
        size_t n = 0;
        for (size_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, at + 1))
            ++n;
        return n;
    }

    TEST(diag_report_keeps_clean_fields_and_a_decoded_note)
    {
        diag::Report r;
        CHECK(diag::parse(p::words("DIAG v=1 why=periodic fps=59.8 lobby=AB2C note=slow%20and%20laggy%20caf%C3%A9"), r));
        CHECK(r.get("fps") == "59.8" && r.get("why") == "periodic" && r.get("lobby") == "AB2C");
        CHECK(r.get("missing").empty());
        CHECK(r.note == "slow and laggy caf\xc3\xa9");
        CHECK(diag::format(r) == "v=1 why=periodic fps=59.8 lobby=AB2C note=\"slow and laggy caf\xc3\xa9\"");
    }

    TEST(diag_report_drops_bad_keys_long_values_control_characters_and_bad_notes)
    {
        diag::Report r;
        CHECK(diag::parse(p::words("DIAG Bad-Key=1 ok=1 long=" + std::string(diag::kMaxValueBytes + 1, 'x') + " a=b=c quote=a\"b empty= noeq 9x=1 " +
                                   "note=a%0Ab%00c%7F%22quoted%22%5Cslash"), r));
        CHECK(r.fields.size() == 1u && r.get("ok") == "1");   // the bad key, the long value, a second '=', a quote, an empty value, a word without '=' are dropped
        CHECK(r.note == "abc\"quoted\"\\slash");               // control characters go, the rest stays
        CHECK(diag::format(r) == "ok=1 note=\"abc\\\"quoted\\\"\\\\slash\"");   // quotes and backslashes are escaped in the log line

        diag::Report bad;
        CHECK(diag::parse(p::words("DIAG ok=1 note=%FF%FEbad"), bad));
        CHECK(bad.note.empty());   // not UTF-8: the note is dropped, the numbers stay
        diag::Report long_;
        CHECK(diag::parse(p::words("DIAG note=" + std::string(diag::kMaxNoteBytes + 50, 'n')), long_));
        CHECK(long_.note.size() == diag::kMaxNoteBytes);
        diag::Report many;
        std::string line = "DIAG";
        for (size_t i = 0; i < diag::kMaxFields + 10; ++i)
            line += " k" + std::to_string(i) + "=1";
        CHECK(diag::parse(p::words(line), many) && many.fields.size() == diag::kMaxFields);
        // a page's last report holds the window (web/diag.js windowFields, up to 44 with the input latency and the game thread's
        // time), the base (v, why, seq, build, lobby, name, hz, players) and the device (deviceFields, up to 12): all of it has to fit
        CHECK(diag::kMaxFields >= 44u + 8u + 12u);
        diag::Report none;
        CHECK(!diag::parse(p::words("DIAG"), none));
        CHECK(!diag::parse(p::words("DIAG Bad-Key=1"), none));
    }

    TEST(diag_archive_writes_per_match_files_and_prunes_old_ones_and_the_oldest_over_the_cap)
    {
        const fs::path dir = tempDir("archive");
        diag::Limits lim;
        lim.keepDays = 7;
        lim.maxTotalBytes = 300;
        lim.maxFileBytes = 100;
        diag::Archive a(dir.string(), lim);
        CHECK(a.enabled());
        const std::string f1 = a.begin("AB2C", "match");
        CHECK(f1.size() > 15u && f1.find("-AB2C-match.log") != std::string::npos);
        a.append(f1, "line one");
        a.append(f1, "line two");
        CHECK(readFile(dir / f1) == "line one\nline two\n");
        CHECK(a.latest("AB2C") == f1 && a.latest("ZZZZ").empty());
        const std::string f1b = a.begin("AB2C", "match");   // a second one in the same second is its own file
        CHECK(f1b != f1 && a.latest("AB2C") == f1b);

        for (int i = 0; i < 20; ++i)
            a.append(f1, std::string(20, 'x'));   // past the per-file cap: dropped, with one marker
        const std::string capped = readFile(dir / f1);
        CHECK(capped.size() < 100u + 60u && countOf(capped, "truncated") == 1u);

        const std::string stale = a.begin("OLD2", "lobby");
        a.append(stale, "old");
        fs::last_write_time(dir / stale, fs::file_time_type::clock::now() - std::chrono::hours(24 * 8));
        a.prune();
        CHECK(!fs::exists(dir / stale) && fs::exists(dir / f1));

        // over the total: the oldest go first, the newest stays
        std::vector<std::string> names;
        for (int i = 0; i < 4; ++i)
        {
            names.push_back(a.begin("T" + std::to_string(i) + "XX", "match"));
            a.append(names.back(), std::string(90, 'y'));
            fs::last_write_time(dir / names.back(), fs::file_time_type::clock::now() - std::chrono::hours(1 + (3 - i)));
        }
        a.prune();
        uint64_t total = 0;
        for (const auto &e : fs::directory_iterator(dir))
            total += fs::file_size(e.path());
        CHECK(total <= lim.maxTotalBytes);
        CHECK(fs::exists(dir / names[3]) && !fs::exists(dir / names[0]));
    }

    TEST(diag_archive_is_off_without_a_folder)
    {
        diag::Archive a("", diag::Limits{});
        CHECK(!a.enabled());
        CHECK(a.begin("AB2C", "match").empty());
        a.append("", "nowhere");
        a.prune();
    }

    // a page's report is journaled under its player's name and lobby, in that lobby's file; chat text never reaches the files
    TEST(diag_report_is_filed_under_the_player_and_never_holds_the_chat)
    {
        const fs::path dir = tempDir("report");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        a.sendLine("CHAT my secret plans");
        a.sendLine("DIAG v=1 why=join cores=8 dpr=2 ua=Chrome-131");
        a.sendLine("DIAG v=1 why=periodic fps=58.1 gfps=30 lobby=ZZZZ name=Mallory");   // what the connection is in wins over what it claims
        const std::string all = waitForDiag(dir, "fps=58.1");
        CHECK(all.find("src=client lobby=" + code + " player=Ana v=1 why=join cores=8 dpr=2 ua=Chrome-131") != std::string::npos);
        CHECK(all.find("player=Ana v=1 why=periodic fps=58.1 gfps=30") != std::string::npos);
        CHECK(all.find("Mallory") == std::string::npos && all.find("ZZZZ") == std::string::npos);
        CHECK(all.find("secret") == std::string::npos);
        CHECK(all.size() > 21u && all[4] == '-' && all[10] == 'T' && all[19] == 'Z' && all[20] == ' ');   // each line starts with an ISO UTC time
    }

    // a member's join names their country as Cloudflare saw it (for where players are; never their address), "-" when nobody said
    TEST(diag_join_names_the_members_country)
    {
        const fs::path dir = tempDir("country");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        wotm_net::WsLink b;
        std::string err;
        CHECK(b.connect(wsUrl(cfg, "/lobby"), 2000, err, "CF-Connecting-IP: 198.51.100.7\r\nCF-IPCountry: BR\r\n"));
        b.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
        CHECK(readUntil(b, "WELCOME") == "WELCOME 1");
        b.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(b, "JOINED") == "JOINED " + code);
        const std::string all = waitForDiag(dir, "player=Bia");
        CHECK(all.find("event=join player=Ana transport=tcp half_rate=0 country=- via=- members=1") != std::string::npos);
        CHECK(all.find("event=join player=Bia transport=ws half_rate=0 country=BR via=proxied members=2") != std::string::npos);
        CHECK(all.find("198.51.100.7") == std::string::npos);
    }

    // the visitor count takes a browser's /lobby socket (once per distinct address, countries from Cloudflare's header) and nothing else:
    // not a /match socket and not a native client's TCP lobby
    TEST(server_counts_browser_lobby_connections_as_visitors)
    {
        ServerConfig cfg = wsTestConfig();
        RunningServer rs(cfg);
        CHECK(rs.ok);
        const auto lobbySocket = [&](wotm_net::WsLink &l, const std::string &headers) {
            std::string err;
            CHECK(l.connect(wsUrl(cfg, "/lobby"), 2000, err, headers));
            l.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1");
            CHECK(readUntil(l, "WELCOME").rfind("WELCOME", 0) == 0);
        };
        LineSocket tcp;
        CHECK(hello(tcp, cfg.port) == "WELCOME 0");
        wotm_net::WsLink match;
        std::string err;
        CHECK(match.connect(wsUrl(cfg, "/match"), 2000, err, "CF-Connecting-IP: 198.51.100.99\r\nCF-IPCountry: FR\r\n"));
        wotm_net::WsLink a, a2, b;
        lobbySocket(a, "CF-Connecting-IP: 198.51.100.7\r\nCF-IPCountry: BR\r\n");
        lobbySocket(a2, "CF-Connecting-IP: 198.51.100.7\r\nCF-IPCountry: BR\r\n");
        lobbySocket(b, "CF-Connecting-IP: 198.51.100.8\r\nCF-IPCountry: USA\r\n");   // not a country code: "-"
        rs.halt();
        const std::string s = rs.server.visitorSummary();
        CHECK(s.find(" connections=3 visitors=2 countries=-:1,BR:1") != std::string::npos);
        CHECK(s.find("198") == std::string::npos);
    }

    // The block hashes after the first 256 (the RAM above 32 MB in use) are compared report-only: a difference goes to the server's
    // log and diagnostics and the match plays on; a member that sends only the 256 (an older build) is left out of that comparison
    TEST(match_reports_upper_memory_differences_without_ending_the_match)
    {
        const fs::path dir = tempDir("upper");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia", "Caio"}, {3, 1, 2});
        MatchClient a, b, c;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err) && c.start(clientFor(cfg.port, *ms[2]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000) && waitStartedRunning(c, 5000));
        std::vector<uint64_t> upperA(512, 7), upperB(512, 7), lowerOnly(256, 7);
        upperB[256 + 3] = 8;   // guest 0x2060000
        a.sendHash(31, 500, upperA);
        b.sendHash(31, 500, upperB);
        c.sendHash(31, 500, lowerOnly);
        const std::string all = waitForDiag(dir, "event=state_report");
        CHECK(all.find("event=state_report frame=31 differ=Bia blocks=1") != std::string::npos);
        CHECK(countOf(all, "event=state_report") == 1u);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        for (MatchClient *x : {&a, &b, &c})
            CHECK(x->status() == Status::Running);
        // a difference that stays is logged kStateReports (5) times per match, not on every frame
        for (uint32_t f = 63; f < 63 + 32 * 8; f += 32)
        {
            a.sendHash(f, 500, upperA);
            b.sendHash(f, 500, upperB);
            c.sendHash(f, 500, lowerOnly);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(countOf(waitForDiag(dir, "event=state_report"), "event=state_report") == 5u);
    }

    // once the match has stopped on a desync, later frames' upper memory is not reported
    TEST(match_reports_no_upper_memory_difference_after_a_desync)
    {
        const fs::path dir = tempDir("upperdesync");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        MatchClient a, b;
        std::string err;
        CHECK(a.start(clientFor(cfg.port, *ms[0]), err) && b.start(clientFor(cfg.port, *ms[1]), err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        std::vector<uint64_t> upperA(512, 7), upperB(512, 7);
        upperB[256 + 3] = 8;
        a.sendHash(31, 500);
        b.sendHash(31, 501);
        waitForDiag(dir, "event=desync ");
        a.sendHash(63, 600, upperA);   // a later frame that arrives after the match stopped
        b.sendHash(63, 600, upperB);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(countOf(waitForDiag(dir, "event=desync "), "event=state_report") == 0u);
    }

    // A page on the direct hostname has no Cloudflare in front, so it says its own country (from Cloudflare's /cdn-cgi/trace, which
    // keeps no address here) and which path it took (HELLO country=<XX> path=direct|proxied|fallback). Cloudflare's header wins over the claim,
    // and anything that is not a country code or a known path is left out
    TEST(hello_country_and_path_reach_the_join_event_and_the_summary)
    {
        const fs::path dir = tempDir("hellopath");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        const auto join = [&](const std::string &headers, const std::string &hello, const std::string &name, std::string &code) {
            wotm_net::WsLink l;
            std::string err;
            CHECK(l.connect(wsUrl(cfg, "/lobby"), 2000, err, headers));
            l.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1 " + hello);
            CHECK(readUntil(l, "WELCOME").rfind("WELCOME", 0) == 0u);
            l.sendLine(code.empty() ? "CREATE Lobby " + name + " 3" : "JOIN " + code + " " + name + " 1");
            const std::string r = readUntil(l, code.empty() ? "CREATED" : "JOINED");
            if (code.empty())
                code = r.substr(8, 4);
            return l;
        };
        std::string code;
        auto ana = join("", "country=br path=direct", "Ana", code);
        auto bia = join("CF-IPCountry: JP\r\n", "country=BR path=proxied", "Bia", code);
        auto cy = join("", "country=<s> path=sideways", "Cy", code);
        auto di = join("", "country=T1", "Di", code);
        auto eve = join("CF-IPCountry: DE\r\n", "path=direct", "Eve", code);   // said direct, arrived through Cloudflare
        const std::string all = waitForDiag(dir, "player=Eve");
        CHECK(all.find("event=join player=Ana transport=ws half_rate=0 country=BR via=direct members=1") != std::string::npos);
        CHECK(all.find("event=join player=Bia transport=ws half_rate=0 country=JP via=proxied members=2") != std::string::npos);
        CHECK(all.find("event=join player=Cy transport=ws half_rate=0 country=- via=- members=3") != std::string::npos);
        CHECK(all.find("event=join player=Di transport=ws half_rate=0 country=T1 via=- members=4") != std::string::npos);
        CHECK(all.find("event=join player=Eve transport=ws half_rate=0 country=DE via=fallback members=5") != std::string::npos);
    }

    // After a match the page is back on its front panel, with no lobby connection: its report says which lobby and who it was. Nothing
    // proves that, so it is filed apart (reports-<date>.log) and labeled as a claim: it can't put lines into a lobby's own file
    TEST(diag_report_from_outside_a_lobby_is_filed_apart_as_a_claim)
    {
        const fs::path dir = tempDir("stray");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a, stray;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        CHECK(hello(stray, cfg.port) == "WELCOME 1");
        stray.sendLine("DIAG v=1 why=report lobby=" + code + " name=Ana fps=12 note=laggy%20after%20the%20first%20minute");
        stray.sendLine("DIAG v=1 why=report lobby=WXYZ name=Zed fps=13 note=no%20such%20lobby");
        stray.sendLine("DIAG v=1 why=report fps=14");
        const std::string all = waitForDiag(dir, "fps=14");
        CHECK(all.find("src=client_outside claimed_lobby=" + code + " claimed_player=Ana v=1 why=report fps=12 note=\"laggy after the first minute\"") !=
              std::string::npos);
        CHECK(all.find("src=client_outside claimed_lobby=WXYZ claimed_player=Zed v=1 why=report fps=13") != std::string::npos);
        CHECK(all.find("src=client_outside claimed_lobby=- claimed_player=- v=1 why=report fps=14") != std::string::npos);
        size_t looseFiles = 0;
        for (const auto &e : fs::directory_iterator(dir))
        {
            const std::string name = e.path().filename().string();
            if (name.rfind("reports-", 0) == 0)
            {
                ++looseFiles;
                CHECK(readFile(e.path()).find("fps=12") != std::string::npos);
            }
            else
                CHECK(readFile(e.path()).find("fps=12") == std::string::npos);   // the lobby's own file never holds a claim
        }
        CHECK(looseFiles == 1u);
    }

    // a client's keys never read as the server's: the line's own fields (src, lobby, player, event, ...) can't be repeated by a report
    TEST(diag_report_cannot_repeat_the_servers_own_keys)
    {
        const fs::path dir = tempDir("keys");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(a, "Lobby", "Ana", 3);
        a.sendLine("DIAG src=server event=match_over player=Bia slot=1 transport=ws fps=9");
        const std::string all = waitForDiag(dir, "fps=9");
        CHECK(all.find("src=client lobby=" + code + " player=Ana fps=9") != std::string::npos);
        CHECK(countOf(all, "event=match_over") == 0u && all.find("player=Bia") == std::string::npos && all.find("slot=1") == std::string::npos);
    }

    // a lobby member can't fill a file so far that the server's own lines stop: reports only get part of the cap
    TEST(diag_reports_leave_room_for_the_servers_own_lines)
    {
        const fs::path dir = tempDir("room");
        diag::Limits lim;
        lim.maxFileBytes = 400;
        diag::Archive a(dir.string(), lim);
        const std::string file = a.begin("AB2C", "match");
        for (int i = 0; i < 20; ++i)
            a.append(file, std::string(40, 'c'), false);
        const size_t afterClients = readFile(dir / file).size();
        CHECK(afterClients <= 300u + 60u);   // three quarters of the cap, plus the one marker line
        a.append(file, std::string(40, 's'), true);
        a.append(file, std::string(40, 's'), true);
        CHECK(readFile(dir / file).find(std::string(40, 's')) != std::string::npos);
        CHECK(readFile(dir / file).size() <= 400u + 60u);
    }

    TEST(diag_reports_are_rate_limited_per_connection)
    {
        const fs::path dir = tempDir("rate");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        createLobby(a, "Lobby", "Ana", 3);
        for (int i = 0; i < p::kDiagBurst + 25; ++i)
            a.sendLine("DIAG v=1 why=periodic fps=" + std::to_string(i));
        a.sendLine("PING-LIKE flush");   // answered with an ERROR once every line before it was handled
        CHECK(readUntil(a, "ERROR").rfind("ERROR unknown command", 0) == 0);
        CHECK(countOf(readDiagDir(dir), "why=periodic") == static_cast<size_t>(p::kDiagBurst));
    }

    TEST(diag_needs_a_hello_and_the_file_only_exists_when_a_folder_is_set)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);   // no diag folder: reports are only journaled
        LineSocket raw;
        CHECK(raw.connect("127.0.0.1", cfg.port, 2000));
        raw.sendLine("DIAG v=1 fps=1");
        CHECK(readUntil(raw, "ERROR").rfind("ERROR send HELLO first", 0) == 0);
        LineSocket a;
        CHECK(hello(a, cfg.port) == "WELCOME 0");
        a.sendLine("DIAG v=1 fps=1");
        a.sendLine("DIAG garbage");   // nothing usable: ignored, no answer
        a.sendLine("LIST");
        CHECK(readUntil(a, "END") == "END");   // the connection still works
    }

    // the server's own view of each player in a started match: transport, Hz, delay, round trip, how input packets arrived
    TEST(diag_server_view_reports_each_player_of_a_match)
    {
        const fs::path dir = tempDir("view");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        cfg.diagEveryMs = 150;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        exchange(a, b, 120);
        const std::string all = waitForDiag(dir, "player=Bia slot=1");
        CHECK(all.find("event=match_start players=2 hz=60") != std::string::npos);
        CHECK(all.find("src=server lobby=") != std::string::npos);
        CHECK(all.find("player=Ana slot=0 transport=enet hz=60 delay=") != std::string::npos);
        CHECK(all.find("player=Bia slot=1 transport=ws hz=60 delay=") != std::string::npos);
        CHECK(all.find("in_pkts=") != std::string::npos && all.find("in_gap_max_ms=") != std::string::npos && all.find("behind_max=") != std::string::npos);
        size_t files = 0;
        for (const auto &e : fs::directory_iterator(dir))
            files += e.path().filename().string().find("-match.log") != std::string::npos ? 1 : 0;
        CHECK(files == 1u);
    }

    // a player's whole match in one line: the server's round trips and delays, what the page said about its main thread and waits
    TEST(player_summary_reports_ping_delay_and_the_pages_lag_and_waits)
    {
        diag::PlayerSummary s;
        CHECK(s.format() == "delay_min=0 delay_max=0 reports=0");   // no round trip was sampled: no ping is claimed
        for (uint32_t ms : {40u, 50u, 60u, 70u, 80u, 90u, 100u, 110u, 120u, 500u})
            s.addRtt(ms);
        for (uint32_t d : {3u, 5u, 4u})
            s.addDelay(d);
        diag::Report r1, r2, bad;
        CHECK(diag::parse(p::words("DIAG lag_ms=1.5 lag_max_ms=9 waits_tot=4 wait_tot_ms=120 ua=Chrome-131"), r1));
        CHECK(diag::parse(p::words("DIAG lag_ms=0.5 lag_max_ms=30 waits_tot=9 wait_tot_ms=300 ua=Chrome-131"), r2));
        CHECK(diag::parse(p::words("DIAG lag_ms=x lag_max_ms= fps=3"), bad));
        s.addReport(r1), s.addReport(r2), s.addReport(bad);   // a report without usable numbers still counts as a report
        CHECK(s.format() ==
              "rtt_med_ms=90 rtt_p95_ms=500 rtt_max_ms=500 delay_min=3 delay_max=5 reports=3 lag_med_ms=1.5 lag_max_ms=30 waits=9 wait_ms=300 ua=Chrome-131");
    }

    // a page's numbers are its own claims: values that are not plain non-negative decimals in a sane range are dropped (a NaN would break
    // the sort of the lag samples, an exponent could overflow a line), a later zero report cannot wipe the totals, and the browser name is a short token
    TEST(player_summary_drops_hostile_numbers_and_keeps_the_totals)
    {
        diag::PlayerSummary s;
        const auto report = [&](const std::string &line) {
            diag::Report r;
            diag::parse(p::words("DIAG " + line), r);
            s.addReport(r);
        };
        for (const char *bad : {"nan", "NaN", "inf", "-inf", "infinity", "-1", "1e300", "1e5", "0x10", "+5", "1.5.2", "99999999", ".", "1,5"})
        {
            report(std::string("lag_ms=") + bad + " lag_max_ms=" + bad + " waits_tot=" + bad + " wait_tot_ms=" + bad);
            report(std::string("lag_ms=2 lag_max_ms=20 waits_tot=3 wait_tot_ms=90"));
        }
        const std::string text = s.format();
        CHECK(text.find("nan") == std::string::npos && text.find("inf") == std::string::npos && text.find("e+") == std::string::npos);
        CHECK(text.find("lag_med_ms=2.0 lag_max_ms=20 waits=3 wait_ms=90") != std::string::npos);
        report("waits_tot=1 wait_tot_ms=1");   // an older or smaller total never lowers the one already seen
        CHECK(s.format().find("waits=3 wait_ms=90") != std::string::npos);
        diag::PlayerSummary w;
        {
            diag::Report only;
            diag::parse(p::words("DIAG lag_ms=7.5"), only);   // a typical lag never reads above the largest one
            w.addReport(only);
            CHECK(w.format().find("lag_med_ms=7.5 lag_max_ms=8") != std::string::npos);
        }
        diag::PlayerSummary u;
        diag::Report r;
        for (const char *ua : {"Chrome-131", "198.51.100.7", "Ana:Bia", "averyveryveryverylongbrowsernamethatgoesonandon"})
        {
            diag::parse(p::words(std::string("DIAG ua=") + ua), r);
            u.addReport(r);
        }
        CHECK(u.format().find("ua=Chrome-131") != std::string::npos);
        CHECK(u.format().find("198.51") == std::string::npos && u.format().find("Ana") == std::string::npos && u.format().find("averyvery") == std::string::npos);
    }

    // the newest match file is never pruned for size, even when a summary file is the newest of all; summary files have their own total
    TEST(diag_archive_prune_spares_the_newest_match_file_and_caps_the_summaries)
    {
        const fs::path dir = tempDir("pruneguard");
        diag::Limits lim;
        lim.maxTotalBytes = 100;
        lim.maxSummaryBytes = 100;
        diag::Archive a(dir.string(), lim);
        const std::string m1 = a.begin("AAAA", "match"), m2 = a.begin("BBBB", "match");
        a.append(m1, std::string(80, 'a'));
        a.append(m2, std::string(80, 'b'));
        fs::last_write_time(dir / m1, fs::file_time_type::clock::now() - std::chrono::hours(3));
        fs::last_write_time(dir / m2, fs::file_time_type::clock::now() - std::chrono::hours(2));
        std::vector<std::string> sums;
        for (int i = 0; i < 4; ++i)
        {
            sums.push_back("summary-2026110" + std::to_string(i + 1) + ".log");
            a.append(sums.back(), std::string(60, 's'));
            fs::last_write_time(dir / sums.back(), fs::file_time_type::clock::now() - std::chrono::hours(1 + (3 - i)));
        }
        a.prune();
        CHECK(!fs::exists(dir / m1));
        CHECK(fs::exists(dir / m2));   // the newest match file stays although a summary file is newer
        uint64_t summaryTotal = 0;
        for (const auto &e : fs::directory_iterator(dir))
            if (e.path().filename().string().rfind("summary-", 0) == 0)
                summaryTotal += fs::file_size(e.path());
        CHECK(summaryTotal <= lim.maxSummaryBytes + 61u);   // the newest summary file stays even over the cap
        CHECK(fs::exists(dir / sums[3]) && !fs::exists(dir / sums[0]));
    }


    // two files with the same modification time (a coarse clock, a restored backup): the later name counts as the newer, so which one stays is not left to chance
    TEST(diag_archive_prune_breaks_modification_time_ties_by_name)
    {
        const fs::path dir = tempDir("prunetie");
        diag::Limits lim;
        lim.maxTotalBytes = 100;
        diag::Archive a(dir.string(), lim);
        const auto when = fs::file_time_type::clock::now() - std::chrono::hours(1);
        for (const char *name : {"20261101-100000-BBBB-match.log", "20261101-100000-AAAA-match.log"})
        {
            a.append(name, std::string(80, 'x'));
            fs::last_write_time(dir / name, when);
        }
        a.prune();
        CHECK(fs::exists(dir / "20261101-100000-BBBB-match.log") && !fs::exists(dir / "20261101-100000-AAAA-match.log"));
    }

    // the summary files outlive the match files (summaryKeepDays), and the match files' size total does not count them
    TEST(diag_archive_keeps_summary_files_longer_than_match_files)
    {
        const fs::path dir = tempDir("summarykeep");
        diag::Limits lim;
        lim.keepDays = 7;
        lim.summaryKeepDays = 60;
        lim.maxTotalBytes = 50;
        diag::Archive a(dir.string(), lim);
        const std::string recent = "summary-20261101.log", old = "summary-20260101.log", match = a.begin("AB2C", "match");
        CHECK(a.summaryFile().rfind("summary-", 0) == 0u && a.summaryFile().size() == std::string("summary-20261101.log").size());
        a.append(recent, std::string(40, 'a'));
        a.append(old, std::string(40, 'b'));
        a.append(match, std::string(40, 'c'));
        fs::last_write_time(dir / recent, fs::file_time_type::clock::now() - std::chrono::hours(24 * 30));
        fs::last_write_time(dir / old, fs::file_time_type::clock::now() - std::chrono::hours(24 * 61));
        fs::last_write_time(dir / match, fs::file_time_type::clock::now() - std::chrono::hours(24 * 8));
        a.prune();
        CHECK(fs::exists(dir / recent));
        CHECK(!fs::exists(dir / old));
        CHECK(!fs::exists(dir / match));
    }

    // when a match ends the server writes each player's summary: into the match's file with their name, and into the day's summary file
    // without it (their country as Cloudflare saw it, a slot number, the transport and the numbers above)
    TEST(diag_match_end_writes_each_players_summary_without_their_name)
    {
        const fs::path dir = tempDir("summary");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        cfg.summaryMinSecs = 0;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        ms[0]->socket.sendLine("DIAG v=1 why=periodic lag_ms=2.5 lag_max_ms=9 waits_tot=4 wait_tot_ms=120 ua=Chrome-131");
        exchange(a, b, 120);
        a.stop();
        b.stop();
        const std::string all = waitForDiag(dir, "event=match_over");
        CHECK(all.find("event=summary player=Ana slot=0 country=- via=- transport=enet hz=60 players=2") != std::string::npos);
        CHECK(all.find("event=summary player=Bia slot=1 country=- via=- transport=ws hz=60 players=2") != std::string::npos);
        CHECK(all.find("lag_med_ms=2.5 lag_max_ms=9 waits=4 wait_ms=120 ua=Chrome-131") != std::string::npos);
        std::string day;
        for (const auto &e : fs::directory_iterator(dir))
            if (e.path().filename().string().rfind("summary-", 0) == 0)
                day += readFile(e.path());
        CHECK(countOf(day, "src=server lobby=") == 2u);
        CHECK(day.find("slot=0 country=- via=- transport=enet hz=60 players=2 secs=") != std::string::npos);
        CHECK(day.find("Ana") == std::string::npos && day.find("Bia") == std::string::npos && day.find("player=") == std::string::npos);
    }

    // the match's own file always has each player's summary (a player who dropped early is the interesting one); the day's file, which a lobby opened
    // and closed over and over could fill, only gets matches of two or more players that lasted summaryMinSecs
    TEST(diag_short_matches_keep_their_summary_in_the_match_file_only)
    {
        const fs::path dir = tempDir("shortsummary");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        exchange(a, b, 30);
        a.stop();
        b.stop();
        const std::string all = waitForDiag(dir, "event=match_over");
        CHECK(all.find("event=match_over") != std::string::npos);
        CHECK(countOf(all, "event=summary player=") == 2u);
        for (const auto &e : fs::directory_iterator(dir))
            CHECK(e.path().filename().string().rfind("summary-", 0) != 0u);
    }

    // the day's file takes a match that lasted summaryMinSecs with all its players, one that left within seconds included: its length is the match's
    TEST(diag_day_summary_counts_the_match_length_not_each_players)
    {
        const fs::path dir = tempDir("matchlength");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        cfg.summaryMinSecs = 1;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana", "Bia"}, {3, 1});
        ClientConfig ca = clientFor(cfg.port, *ms[0]), cb = clientFor(cfg.port, *ms[1]);
        cb.host = wsUrl(cfg, "/match");
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        exchange(a, b, 10);
        b.stop();   // Bia leaves at once; Ana plays on past the minimum
        std::this_thread::sleep_for(std::chrono::milliseconds(1300));
        a.stop();
        waitForDiag(dir, "event=match_over");
        std::string day;
        for (const auto &e : fs::directory_iterator(dir))
            if (e.path().filename().string().rfind("summary-", 0) == 0)
                day += readFile(e.path());
        CHECK(countOf(day, "event=summary") == 2u);
    }

    // only a browser says a country: a native client's HELLO country= is not taken
    TEST(hello_country_is_taken_from_browsers_only)
    {
        const fs::path dir = tempDir("tcpcountry");
        ServerConfig cfg = testConfig();
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(hello(a, cfg.port, "b1", "country=BR path=direct") == "WELCOME 0");
        createLobby(a, "Lobby", "Ana", 3);
        const std::string all = waitForDiag(dir, "player=Ana");
        CHECK(all.find("event=join player=Ana transport=tcp half_rate=0 country=- via=- members=1") != std::string::npos);
    }

    // a page's match socket that came through Cloudflare carries its header, which beats the country the page said in its lobby HELLO:
    // Bia's lobby claimed BR on the direct path, her /match socket arrived with CF-IPCountry: JP, so her summary says JP
    TEST(match_socket_cloudflare_country_beats_the_lobby_claim)
    {
        const fs::path dir = tempDir("matchcountry");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        cfg.summaryMinSecs = 0;
        RunningServer rs(cfg);
        Member ana;
        CHECK(hello(ana.socket, cfg.port) == "WELCOME 0");
        const std::string code = createLobby(ana.socket, "Lobby", "Ana", 3);
        wotm_net::WsLink lobby;
        std::string err;
        CHECK(lobby.connect(wsUrl(cfg, "/lobby"), 2000, err));
        lobby.sendLine("HELLO " + std::to_string(p::kProtocol) + " b1 country=BR path=direct");
        CHECK(readUntil(lobby, "WELCOME").rfind("WELCOME", 0) == 0u);
        lobby.sendLine("JOIN " + code + " Bia 1");
        CHECK(readUntil(lobby, "JOINED") == "JOINED " + code);
        ana.socket.sendLine("START");
        ana.match = p::keyValues(p::words(readUntil(ana.socket, "MATCH")));
        const auto bia = p::keyValues(p::words(readUntil(lobby, "MATCH")));
        CHECK(bia.count("token") == 1u);
        MatchClient a;
        CHECK(a.start(clientFor(cfg.port, ana), err));
        wotm_net::WsLink match;
        CHECK(match.connect(wsUrl(cfg, "/match"), 2000, err, "CF-IPCountry: JP\r\n"));
        p::Join j;
        j.token = bia.count("token") ? bia.at("token") : "", j.buildId = "b1", j.configHash = "cfg", j.name = "Bia";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        match.sendPacket(packet);
        const RunDeadline until(5000);
        while (!a.waitStarted(10) && !until.passed())
        {
            match.pump();
            std::vector<uint8_t> in;
            while (match.nextPacket(in))
            {
            }
        }
        CHECK(a.waitStarted(10));
        a.stop();
        match.close();
        const std::string all = waitForDiag(dir, "event=match_over");
        CHECK(all.find("event=summary player=Bia slot=1 country=JP via=fallback transport=ws") != std::string::npos);
    }

    TEST(diag_one_player_matches_write_no_day_summary)
    {
        const fs::path dir = tempDir("oneplayer");
        ServerConfig cfg = wsTestConfig();
        cfg.diagDir = dir.string();
        cfg.summaryMinSecs = 0;
        RunningServer rs(cfg);
        auto ms = formMatch(cfg.port, {"Ana"}, {3});
        ClientConfig ca = clientFor(cfg.port, *ms[0]);
        MatchClient a;
        std::string err;
        CHECK(a.start(ca, err));
        CHECK(waitStartedRunning(a, 5000));
        a.stop();
        const std::string all = waitForDiag(dir, "event=match_over");
        CHECK(countOf(all, "event=summary player=Ana") == 1u);
        for (const auto &e : fs::directory_iterator(dir))
            CHECK(e.path().filename().string().rfind("summary-", 0) != 0u);
    }

    // ---- the global world: a server-owned room that is always joinable (docs/investigacoes/2026-11-30/global-world) ----

    ServerConfig worldConfig()
    {
        ServerConfig c = testConfig();
        c.world = true;
        c.worldStartWaitMs = 300;
        c.worldMods = "jump";
        c.worldBots = true;   // most world tests are about bot seats and drop-in; the no-bots default has tests of its own
        return c;
    }

    // When a world's MATCH lines are due at the latest, counted from its first member's join (now): the world starts worldStartWaitMs
    // after it (at most a minute counted: a test that sets more expects the room to fill first), and a machine under load sends the
    // line late, so a line read's 5 s more, of the time this process runs (RunDeadline). One time for every member of a room, so each
    // waits only until then
    using Due = RunDeadline;
    Due worldMatchDue(const ServerConfig &cfg)
    {
        return RunDeadline(static_cast<int>(std::clamp<int64_t>(cfg.worldStartWaitMs, 0, 60000) + 5000));
    }

    // a world's MATCH line, as key=value pairs, read until `due`; none by then throws (the test stops there, its reason named, instead of
    // going on with an empty line)
    std::map<std::string, std::string> worldMatch(wotm_net::LineLink &s, Due due)
    {
        const int ms = std::clamp(due.leftMs(), 1, 65000);
        const std::string line = readUntil(s, "MATCH ", ms);
        if (line.empty())
            throw std::runtime_error("no MATCH line within " + std::to_string(ms) + " ms");
        return p::keyValues(p::words(line));
    }
    // the same for a fight that is made at once (a room that filled, or one already running): a line read's 5 s
    std::map<std::string, std::string> worldMatch(wotm_net::LineLink &s)
    {
        return worldMatch(s, RunDeadline(5000));
    }

    // a MATCH field, "" when the line has none (a fight with no bots has no bots=)
    std::string matchField(const std::map<std::string, std::string> &match, const std::string &key)
    {
        const auto it = match.find(key);
        return it == match.end() ? std::string() : it->second;
    }

    constexpr int kWorldPicks[8] = {1, 2, 3, 4, 5, 7, 8, 9};   // eight of the ten playable species

    // a MATCH line's comma list ("3,1,7")
    std::vector<std::string> splitList(const std::string &s)
    {
        std::vector<std::string> out;
        size_t at = 0;
        for (size_t comma; (comma = s.find(',', at)) != std::string::npos; at = comma + 1)
            out.push_back(s.substr(at, comma - at));
        out.push_back(s.substr(at));
        return out;
    }

    // connects and sends JOIN WRLD; returns the first reply line (JOINED or ERROR)
    std::string joinWorld(LineSocket &s, uint16_t port, const std::string &name, int monster, const std::string &build = "b1",
                          const std::string &helloExtra = "")
    {
        hello(s, port, build, "wire=" + std::to_string(p::kWire) + (helloExtra.empty() ? "" : " " + helloExtra));
        s.sendLine("JOIN WRLD " + name + " " + std::to_string(monster));
        return readUntil(s, "");
    }

    TEST(world_room_is_listed_from_the_start_with_fixed_settings_and_no_owner)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket watcher;
        hello(watcher, cfg.port);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY") == "LOBBY WRLD waiting 0/8 open World - -");
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        CHECK(readUntil(a, "MEMBERS") == "MEMBERS WRLD - Ana:3");   // nobody owns it
        a.sendLine("SET stage=2");
        CHECK(readUntil(a, "ERROR").find("world") != std::string::npos);
        a.sendLine("START");
        CHECK(readUntil(a, "ERROR").find("world") != std::string::npos);
    }

    TEST(world_plays_low_health_growth_and_kill_counting_unless_told_otherwise)
    {
        ServerConfig cfg = testConfig();
        cfg.world = true;
        cfg.worldStartWaitMs = 600000;
        CHECK(cfg.worldMods == "glass,grow,kills");
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=glass,grow,kills bots=0");
    }

    // ---- the world's stage rotation and vote (wotm_world_stages.hpp) ----

    TEST(world_stage_list_is_stock_city_numbers_without_repeats)
    {
        namespace ws = wotm::worldstages;
        std::vector<std::string> list;
        CHECK(ws::parseList("1,2,4,7,9,11", list) && list.size() == 6 && list[0] == "1" && list[5] == "11");
        CHECK(ws::parseList(ws::kDefaultCities, list) && list.size() >= 2);
        CHECK(!ws::parseList("", list));
        CHECK(!ws::parseList("9", list));          // one city is no rotation
        CHECK(!ws::parseList("9,9", list));        // the same city twice
        CHECK(!ws::parseList("9,x", list));        // not a stage
        CHECK(!ws::parseList("9,mymap", list));    // a saved map is not a stock city: its files are not on every PC
        CHECK(!ws::parseList("9,,4", list));
    }

    TEST(world_rotation_goes_down_the_list_and_wraps)
    {
        namespace ws = wotm::worldstages;
        const std::vector<std::string> list = {"1", "4", "9"};
        CHECK(ws::nextInRotation(list, "1") == "4");
        CHECK(ws::nextInRotation(list, "4") == "9");
        CHECK(ws::nextInRotation(list, "9") == "1");
        CHECK(ws::nextInRotation(list, "7") == "1");   // a stage not in the list: the list starts over
    }

    TEST(world_vote_takes_the_most_votes_and_falls_back_to_the_rotation)
    {
        namespace ws = wotm::worldstages;
        const std::vector<std::string> list = {"1", "4", "9", "11"};
        ws::Vote v;
        CHECK(v.winner(list, "4") == "9");              // no votes: the rotation's next
        CHECK(v.cast(list, "4", 7, "11"));
        CHECK(v.winner(list, "4") == "11");             // one vote beats the rotation
        CHECK(v.cast(list, "4", 8, "1"));
        CHECK(v.cast(list, "4", 9, "1"));
        CHECK(v.winner(list, "4") == "1");              // two votes beat one
        CHECK(v.cast(list, "4", 9, "11"));              // a member who votes again moves their vote
        CHECK(v.winner(list, "4") == "11");
        CHECK(v.tally(list, "4") == (std::vector<std::pair<std::string, int>>{{"1", 1}, {"4", 0}, {"9", 0}, {"11", 2}}));
        v.drop(7);                                      // a member who leaves takes their vote back
        CHECK(v.tally(list, "4")[3].second == 1);
    }

    TEST(world_vote_tie_goes_to_the_first_tied_city_after_the_current_one)
    {
        namespace ws = wotm::worldstages;
        const std::vector<std::string> list = {"1", "4", "9", "11"};
        ws::Vote v;
        v.cast(list, "4", 1, "1");
        v.cast(list, "4", 2, "11");
        CHECK(v.winner(list, "4") == "11");   // 1 and 11 tie: 11 comes first after 4
        CHECK(v.winner(list, "11") == "1");   // after 11 the list wraps to 1
        v.cast(list, "4", 3, "9");
        CHECK(v.winner(list, "4") == "9");    // a three-way tie: the first after 4
    }

    TEST(world_vote_refuses_what_is_not_a_choice)
    {
        namespace ws = wotm::worldstages;
        const std::vector<std::string> list = {"1", "4", "9"};
        ws::Vote v;
        CHECK(!v.cast(list, "4", 1, "4"));   // the stage already running is not a next stage
        CHECK(!v.cast(list, "4", 1, "7"));   // not on the list
        CHECK(!v.cast(list, "4", 1, "x"));
        CHECK(v.tally(list, "4")[0].second == 0 && v.winner(list, "4") == "9");
        v.cast(list, "4", 1, "1");
        v.clear();
        CHECK(v.winner(list, "4") == "9");   // a new vote starts empty
    }

    // a world that rotates after 1.2 s, with the vote open for the last 0.8 s, over the list 9, 4, 1
    ServerConfig rotatingWorldConfig()
    {
        ServerConfig c = worldConfig();
        c.worldStages = "9,4,1";
        c.worldRotateMs = 1200;
        c.worldVoteMs = 800;
        return c;
    }

    // the lines up to and including the first one starting with `prefix`, all joined with newlines ("" when it never came within `ms`
    // of the time this process runs: RunDeadline)
    std::string linesUntil(wotm_net::LineLink &s, const std::string &prefix, int ms = 5000)
    {
        std::string all, line;
        const RunDeadline until(ms);
        while (!until.passed())
        {
            line = readUntil(s, "", 500);
            if (line.empty())
                continue;
            all += line + "\n";
            if (line.rfind(prefix, 0) == 0u)
                return all;
        }
        return "";
    }


    // ---- big-map stages and the RAM of each client's game (docs/investigacoes/2026-12-16/supermap-phase2-arena): only a 128 MB game
    // loads a stage whose level patch asks for the big map; a 64 MB one (every player's today) is refused it

    TEST(bigmap_stage_list_and_a_hellos_ram)
    {
        namespace ws = wotm::worldstages;
        std::vector<std::string> big;
        CHECK(ws::parseBigMapList("", big) && big.empty());            // none: the default
        CHECK(ws::parseBigMapList("9", big) && big == std::vector<std::string>{"9"});   // one is enough here
        CHECK(ws::parseBigMapList("4,1", big) && big.size() == 2);
        CHECK(!ws::parseBigMapList("4,4", big) && !ws::parseBigMapList("x", big) && !ws::parseBigMapList("4,,1", big));
        CHECK(ws::isBigMap(big, "4") && !ws::isBigMap(big, "9"));
        CHECK(ws::ramOf("") == 64 && ws::ramOf("64") == 64 && ws::ramOf("128") == 128);
        CHECK(ws::ramOf("12x") == 64 && ws::ramOf("99999") == 64 && ws::ramOf("0") == 64);   // not a size: the 64 MB every build had
        CHECK(!ws::playsBigMaps(64) && ws::playsBigMaps(128) && ws::playsBigMaps(256));
    }

    // the refusal names the stage; in the world it says the next fight plays the city's stock version for such a game
    TEST(bigmap_refusal_says_what_comes_next)
    {
        namespace ws = wotm::worldstages;
        CHECK(ws::bigMapRefusal("4", true).rfind("bigmap-ram ", 0) == 0);
        CHECK(ws::bigMapRefusal("4", true).find("stock version") != std::string::npos);
        CHECK(ws::bigMapRefusal("4", true).find("moves to another city") == std::string::npos);
        CHECK(ws::bigMapRefusal("4", false).find("stage 4") != std::string::npos);
    }

    // a world that starts on a big-map city, and a 64 MB player (no ram= in its HELLO) joins: the world stays on the city and its fight
    // plays the city's stock version (no bigmap=1), which every game loads
    TEST(bigmap_world_plays_the_stock_version_for_a_64_mb_player)
    {
        ServerConfig cfg = rotatingWorldConfig();   // 9, 4, 1: starts on 9
        cfg.bigMapStages = "9";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        const auto match = worldMatch(a);
        CHECK(match.at("stage") == "9" && !match.count("bigmap"));
    }

    // a 128 MB game plays the big-map city; a 64 MB one that comes while that fight runs joins the world without a seat and waits for the
    // next fight: its WORLD lines say why (wait=bigmap), it gets no MATCH now, and the fighters' lines do not say it
    TEST(bigmap_world_64_mb_player_waits_while_a_big_fight_runs)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(a).at("bigmap") == "1");   // her fight runs, big
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");
        const std::string waiting = readUntil(b, "WORLD WRLD");
        CHECK(waiting.find(" fighting ") != std::string::npos && waiting.find(" wait=bigmap") != std::string::npos);
        CHECK(readUntil(b, "MATCH", 1500).empty());
        CHECK(readUntil(a, "WORLD WRLD").find("wait=") == std::string::npos);
    }

    // a fight on a big-map stage says so in its MATCH (bigmap=1): the page loads its 128 MB build for it and the game arms the gate
    TEST(bigmap_match_line_says_bigmap)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(a).at("bigmap") == "1");
        ServerConfig plain = rotatingWorldConfig();
        plain.port = static_cast<uint16_t>(cfg.port + 1);
        RunningServer rp(plain);
        LineSocket b;
        CHECK(joinWorld(b, plain.port, "Bia", 3) == "JOINED WRLD");
        CHECK(worldMatch(b).count("bigmap") == 0);
    }

    // the open-lobby list tells a page that can play big maps (ram=128) that the world's city is one, so it can warm its 128 MB build
    // before it joins; a page without ram= never gets the field (an older page does not know it)
    TEST(bigmap_world_listed_as_a_big_map_to_a_128_mb_page)
    {
        ServerConfig cfg = rotatingWorldConfig();   // 9, 4, 1: starts on 9
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        RunningServer rs(cfg);
        LineSocket big, plain;
        hello(big, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        big.sendLine("LIST");
        CHECK(readUntil(big, "LOBBY").find(" bigmap=1") != std::string::npos);
        hello(plain, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        plain.sendLine("LIST");
        CHECK(readUntil(plain, "LOBBY").find("bigmap") == std::string::npos);
        // a lobby of its own on the same big-map stage is listed without the field: only the world's row carries it
        LineSocket owner;
        hello(owner, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        const std::string code = createLobby(owner, "Fun", "Ola", 2);
        CHECK(!code.empty());
        owner.sendLine("SET stage=9");
        CHECK(readUntil(owner, "SETTINGS " + code + " stage=9").rfind("SETTINGS " + code + " stage=9", 0) == 0);
        readUntil(big, "END");   // the first LIST's end
        big.sendLine("LIST");
        const std::string rows = linesUntil(big, "END");
        CHECK(rows.find("LOBBY WRLD ") != std::string::npos && rows.find("LOBBY " + code + " ") != std::string::npos);
        std::istringstream listed(rows);
        for (std::string row; std::getline(listed, row);)
            if (row.rfind("LOBBY ", 0) == 0)
                CHECK((row.find(" bigmap=1") != std::string::npos) == (row.rfind("LOBBY WRLD ", 0) == 0));
        ServerConfig small = rotatingWorldConfig();   // no big maps
        small.port = static_cast<uint16_t>(cfg.port + 1);
        RunningServer rsm(small);
        LineSocket other;
        hello(other, small.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        other.sendLine("LIST");
        CHECK(readUntil(other, "LOBBY").find("bigmap") == std::string::npos);
    }

    // the rotation and the vote never land on a big-map city when nobody in the world can play it
    // the rotation keeps a big-map city when nobody in the world can play its big version: its fight plays the stock version
    TEST(bigmap_world_rotation_keeps_a_big_map_city_nobody_can_play_big)
    {
        ServerConfig cfg = rotatingWorldConfig();   // 9, 4, 1: 9 is followed by 4
        cfg.bigMapStages = "4";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a).at("stage") == "9");
        const std::string ended = linesUntil(a, "LEFT WRLD");
        CHECK(ended.find("WORLD WRLD rotating stage=9 next=4") != std::string::npos);
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");
        const auto match = worldMatch(b);
        CHECK(match.at("stage") == "4" && !match.count("bigmap"));
    }

    // a player who waits out a big fight is checked like any other for the next fight (its monster must be playable in the world), and
    // takes one of the world's places: with them all taken, the next player hears the world is full
    TEST(bigmap_world_waiters_are_checked_and_take_places)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        cfg.maxPlayers = 5;   // seat 5 is one a joiner could take, so the world is not busy for them
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(a).at("bigmap") == "1");   // her fight runs, big
        LineSocket bad;
        CHECK(joinWorld(bad, cfg.port, "Bad", 6).rfind("ERROR ", 0) == 0);   // the spider has no files on the disc
        LineSocket b, c, d, e, f;
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");   // 4 waiters and Ana: all 5 places
        CHECK(joinWorld(c, cfg.port, "Cai", 5) == "JOINED WRLD");
        CHECK(joinWorld(d, cfg.port, "CPU2", 7) == "JOINED WRLD");   // a bot seat's name: it still counts as a waiter
        CHECK(joinWorld(e, cfg.port, "Eve", 8) == "JOINED WRLD");
        CHECK(joinWorld(f, cfg.port, "Fay", 9).rfind("ERROR world-full ", 0) == 0);
    }

    // a joiner whose seat is reserved (the bot's until its takeover) holds a place too, so the world never takes more members than seats:
    // 1 fighter, 1 reserved joiner and 3 waiters fill 5. A waiter needs no seat: it is let in while a place is free even with no seat a
    // joiner could take (the reserved one was the last). The reserved joiner leaving frees its place
    TEST(bigmap_world_reserved_joiners_hold_places_and_waiters_need_no_seat)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        cfg.maxPlayers = 5;   // seat 5 is the only one a joiner can take
        RunningServer rs(cfg);
        LineSocket a, rex;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(a).at("bigmap") == "1");   // her fight runs, big
        CHECK(joinWorld(rex, cfg.port, "Rex", 2, "b1", "ram=128") == "JOINED WRLD");   // takes seat 5, reserved until a takeover that never comes
        CHECK(worldMatch(rex).count("join"));
        LineSocket b, c, d, e;
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");   // no seat left to take: a waiter still comes in
        CHECK(joinWorld(c, cfg.port, "Cai", 5) == "JOINED WRLD");
        CHECK(joinWorld(d, cfg.port, "Dan", 7) == "JOINED WRLD");
        CHECK(joinWorld(e, cfg.port, "Eve", 8).rfind("ERROR world-full ", 0) == 0);   // Ana, Rex and 3 waiters: all 5 places
        rex.sendLine("LEAVE");
        CHECK(readUntil(rex, "LEFT").rfind("LEFT", 0) == 0);
        LineSocket f;
        CHECK(joinWorld(f, cfg.port, "Fay", 8) == "JOINED WRLD");   // its place is free again
    }

    // a lobby: its owner can't pick a big-map stage while a member's game is 64 MB, and a 64 MB player can't join a lobby on one
    // a watcher loads the stage too: a 64 MB game can't watch the world on a big-map city
    TEST(bigmap_world_refuses_a_64_mb_watcher_on_a_big_map)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        LineSocket w;
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w.sendLine("WATCH WRLD Wes");
        const std::string refused = readUntil(w, "");
        CHECK(refused.rfind("ERROR bigmap-ram ", 0) == 0 && refused.find("stage 9") != std::string::npos);
    }

    // the last 128 MB fighter leaves a fight on a big-map city: the world rotates at once (not at the fight's end, a long wait for the
    // 64 MB players it refuses), and the next city it announces is the one it plays
    TEST(bigmap_world_rotates_early_when_no_128_mb_fighter_remains)
    {
        ServerConfig cfg = rotatingWorldConfig();   // 9, 4, 1
        cfg.worldRotateMs = 60000;
        cfg.bigMapStages = "9";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(a).at("stage") == "9");
        LineSocket w;   // a 128 MB watcher stays
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "") == "JOINED WRLD");
        const auto left = std::chrono::steady_clock::now();
        a.sendLine("LEAVE");
        const std::string rotated = linesUntil(w, "WORLD WRLD rotating stage=9", 8000);
        CHECK(rotated.find("WORLD WRLD rotating stage=9 next=4") != std::string::npos);
        CHECK(std::chrono::steady_clock::now() - left < std::chrono::seconds(8));
        LineSocket b;   // a 64 MB player now joins the world on the city it announced
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump");
    }

    // a vote for a big-map city nobody in the world can play big: the tally, the rotation and the fight all go there, on its stock version
    TEST(bigmap_world_vote_for_a_big_map_announces_the_city_it_plays)
    {
        ServerConfig cfg = rotatingWorldConfig();   // 9, 4, 1
        cfg.worldRotateMs = 2000;
        cfg.bigMapStages = "1";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a).at("stage") == "9");
        CHECK(!linesUntil(a, "WORLD WRLD fighting seats=1/8 stage=9 ends_in=1 vote=1").empty());
        a.sendLine("VOTE 1");
        const std::string tally = linesUntil(a, "WORLD WRLD fighting seats=1/8 stage=9 ends_in=");
        CHECK(tally.find("next=1") != std::string::npos);
        CHECK(linesUntil(a, "WORLD WRLD rotating stage=9").find("WORLD WRLD rotating stage=9 next=1") != std::string::npos);
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS WRLD stage=1 wins=0 mods=jump");
        CHECK(!worldMatch(b).count("bigmap"));
    }

    // the big-map list is the world's: a lobby of its own always plays a city's stock version, so 64 MB and 128 MB games play it together
    // (its MATCH has no bigmap=1, and no game arms the gate)
    TEST(bigmap_private_lobby_plays_the_stock_city)
    {
        ServerConfig cfg = testConfig();
        cfg.bigMapStages = "4";
        RunningServer rs(cfg);
        LineSocket host, big;
        hello(host, cfg.port);
        const std::string code = createLobby(host, "Lob", "Ana", 3);
        CHECK(!code.empty());
        host.sendLine("SET stage=4");   // a 64 MB owner picks it
        CHECK(!linesUntil(host, "SETTINGS " + code + " stage=4").empty());
        hello(big, cfg.port, "b1", "ram=128");
        big.sendLine("JOIN " + code + " Bia 4");   // a 128 MB member joins it
        CHECK(readUntil(big, "JOINED").rfind("JOINED", 0) == 0);
        LineSocket small;   // another 64 MB member joins it while it waits
        hello(small, cfg.port);
        small.sendLine("JOIN " + code + " Cai 5");
        CHECK(readUntil(small, "JOINED").rfind("JOINED", 0) == 0);
        LineSocket lister;   // the list never says the lobby is on a big map, even to a 128 MB page
        hello(lister, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        lister.sendLine("LIST");
        const std::string rows = linesUntil(lister, "END");
        CHECK(rows.find("LOBBY " + code + " ") != std::string::npos);
        std::istringstream listed(rows);
        for (std::string row; std::getline(listed, row);)
            if (row.rfind("LOBBY " + code + " ", 0) == 0)
                CHECK(row.find("bigmap") == std::string::npos);
        host.sendLine("START");
        const std::string hm = readUntil(host, "MATCH"), bm = readUntil(big, "MATCH");
        CHECK(hm.rfind("MATCH ", 0) == 0 && bm.rfind("MATCH ", 0) == 0);
        CHECK(hm.find(" stage=4 ") != std::string::npos && hm.find("bigmap") == std::string::npos && bm.find("bigmap") == std::string::npos);
        LineSocket watcher;   // a 64 MB WATCH during the fight is never refused for the big map
        hello(watcher, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        watcher.sendLine("WATCH " + code + " Wes");
        const std::string watched = readUntil(watcher, "");
        CHECK(!watched.empty() && watched.find("bigmap-ram") == std::string::npos);
    }

    TEST(world_rotates_to_the_next_city_and_sends_everyone_back_to_wait)
    {
        ServerConfig cfg = rotatingWorldConfig();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a).at("stage") == "9");
        const std::string ended = linesUntil(a, "LEFT WRLD");
        CHECK(ended.find("WORLD WRLD rotating stage=9 next=4") != std::string::npos);   // told before it is taken out
        LineSocket b;   // the world waits again, with the next city as its stage
        CHECK(joinWorld(b, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump");
        CHECK(worldMatch(b).at("stage") == "4");
    }

    TEST(world_vote_opens_late_in_the_fight_and_the_winner_is_the_next_city)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 2000;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "MATCH");
        a.sendLine("VOTE 1");
        CHECK(readUntil(a, "ERROR").find("no vote is open") != std::string::npos);   // the window is the last 800 ms
        const std::string open = linesUntil(a, "WORLD WRLD fighting seats=1/8 stage=9 ends_in=1 vote=1");
        CHECK(!open.empty());
        a.sendLine("VOTE 9");
        CHECK(readUntil(a, "ERROR").find("not a choice") != std::string::npos);   // the city already running
        a.sendLine("VOTE 7");
        CHECK(readUntil(a, "ERROR").find("not a choice") != std::string::npos);   // not on the list
        a.sendLine("VOTE 1");
        const std::string tally = linesUntil(a, "WORLD WRLD fighting seats=1/8 stage=9 ends_in=");
        CHECK(!tally.empty());
        CHECK(linesUntil(a, "WORLD WRLD rotating stage=9 next=1").find("next=1") != std::string::npos);   // not the rotation's 4
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 3) == "JOINED WRLD");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS WRLD stage=1 wins=0 mods=jump");
    }

    TEST(world_rotation_sends_one_rotating_line_and_no_fight_state_while_it_empties_the_match)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 900;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        readUntil(b, "MATCH");
        // what the second member hears from the move to its own LEFT: the rotating line, and no WORLD fighting line after it (the vote
        // would open again for the city that comes next)
        const std::string lines = linesUntil(b, "LEFT WRLD");
        const size_t rotating = lines.find("WORLD WRLD rotating");
        CHECK(rotating != std::string::npos);
        CHECK(rotating != std::string::npos && lines.find("WORLD WRLD fighting", rotating) == std::string::npos);
        CHECK(lines.find("vote=1", rotating == std::string::npos ? 0 : rotating) == std::string::npos);
    }

    TEST(world_without_a_vote_goes_by_the_rotation_and_a_vote_outside_the_world_is_refused)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 600;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(linesUntil(a, "WORLD WRLD rotating stage=9 next=4").find("next=4") != std::string::npos);
        LineSocket b;
        hello(b, cfg.port);
        b.sendLine("VOTE 4");
        CHECK(readUntil(b, "ERROR").find("join the world first") != std::string::npos);
    }

    TEST(world_with_rotation_off_keeps_its_stage)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 0;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "MATCH");
        CHECK(linesUntil(a, "LEFT WRLD", 2500).empty());
    }

    TEST(world_first_member_starts_a_countdown_and_the_match_starts_on_its_own)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "WORLD ").rfind("WORLD WRLD waiting seats=1/8 stage=9 start_in=", 0) == 0u);
        const std::map<std::string, std::string> m = worldMatch(a);
        CHECK(m.count("lobby") && m.at("lobby") == "WRLD");
        CHECK(m.at("players") == "8" && m.at("stage") == "9" && m.at("wins") == "0" && m.at("mods") == "jump");
    }

    // a world fight always seats 8 so that a late joiner has a seat to take: the humans take seats 1 to 4 first, then 5 to 8, and
    // every seat nobody took is a bot (bots=<seats>, 0-based like you=) with a free stock species
    TEST(world_fight_seats_eight_with_bots_in_the_seats_nobody_took)
    {
        auto seating = [](int humans) {
            ServerConfig cfg = worldConfig();
            cfg.worldStartWaitMs = 200;
            RunningServer rs(cfg);
            std::vector<std::unique_ptr<LineSocket>> ms;
            for (int i = 0; i < humans; ++i)
            {
                ms.push_back(std::make_unique<LineSocket>());
                CHECK(joinWorld(*ms.back(), cfg.port, "P" + std::to_string(i), kWorldPicks[i]) == "JOINED WRLD");
            }
            std::vector<std::map<std::string, std::string>> out;
            for (auto &s : ms)
                out.push_back(worldMatch(*s));
            return out;
        };
        const auto one = seating(1);
        CHECK(one.size() == 1u && one[0].at("players") == "8" && one[0].at("you") == "0");
        CHECK(one[0].at("bots") == "1,2,3,4,5,6,7");
        const std::vector<std::string> monsters = splitList(one[0].at("monsters"));
        CHECK(monsters.size() == 8u && monsters[0] == "1");
        for (size_t i = 0; i < monsters.size(); ++i)
        {
            CHECK(wotm_monsters::playable(std::atoi(monsters[i].c_str())));
            for (size_t j = 0; j < i; ++j)
                CHECK(monsters[i] != monsters[j]);
        }
        CHECK(splitList(one[0].at("names")).size() == 8u);

        const auto six = seating(6);
        CHECK(six.size() == 6u);
        for (size_t i = 0; i < six.size(); ++i)
            CHECK(six[i].at("you") == std::to_string(i) && six[i].at("bots") == "6,7" && six[i].at("players") == "8");
    }

    // --world-monsters 16: still 8 seats, and 8 more monsters with no seat after them (the game's own AIs, never anyone's), each species
    // at most 4 times (wotm_monsters::kMaxOfOne)
    TEST(world_with_sixteen_monsters_adds_eight_unseated_ones_after_the_seats)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 200;
        cfg.worldMonsters = 16;
        cfg.worldBuild = "b1";
        RunningServer rs(cfg);
        LineSocket s;
        CHECK(joinWorld(s, cfg.port, "P0", kWorldPicks[0]) == "JOINED WRLD");
        const auto m = worldMatch(s);
        CHECK(m.at("players") == "8" && m.at("you") == "0");
        CHECK(m.at("bots") == "1,2,3,4,5,6,7");   // the seats; the unseated monsters are no seat at all
        CHECK(splitList(m.at("names")).size() == 8u);
        const std::vector<std::string> monsters = splitList(m.at("monsters"));
        CHECK(monsters.size() == 16u && monsters[0] == "1");
        std::map<int, int> perSpecies;
        for (const std::string &x : monsters)
        {
            CHECK(wotm_monsters::playable(std::atoi(x.c_str())));
            ++perSpecies[std::atoi(x.c_str())];
        }
        for (const auto &kv : perSpecies)
            CHECK(kv.second <= wotm_monsters::kMaxOfOne);
        // with 4 game players the AIs on m_costume[12] are list positions 12 and 14 (wotm_bigfight.hpp takesModeCostume): no boss there
        CHECK(wotm_monsters::playable(std::atoi(monsters[12].c_str())) && wotm_monsters::playable(std::atoi(monsters[14].c_str())));
    }

    TEST(world_with_sixteen_monsters_and_a_member_below_drop_in_adds_none)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldMonsters = 16;
        cfg.worldBuild = "b1";
        RunningServer rs(cfg);
        LineSocket a;
        hello(a, cfg.port, "b1", "wire=3");
        a.sendLine("JOIN WRLD Ana 3");
        CHECK(readUntil(a, "JOINED") == "JOINED WRLD");
        const auto m = worldMatch(a);
        CHECK(m.at("players") == "1" && splitList(m.at("monsters")).size() == 1u);
    }

    TEST(world_monsters_setting_is_eight_or_up_to_sixteen)
    {
        CHECK(ServerConfig{}.worldMonsters == 8);
        CHECK(Server::worldMonstersFor(0) == 8 && Server::worldMonstersFor(7) == 8 && Server::worldMonstersFor(12) == 12);
        CHECK(Server::worldMonstersFor(16) == 16 && Server::worldMonstersFor(40) == 16);
    }

    TEST(world_fight_monsters_are_the_seats_until_the_setting_passes_eight_and_at_most_the_games_twelve_ais_more)
    {
        CHECK(Server::worldFightMonsters(8, 8) == 8);
        CHECK(Server::worldFightMonsters(4, 8) == 4);   // the default adds nobody, whatever the seat count
        CHECK(Server::worldFightMonsters(2, 8) == 2);
        CHECK(Server::worldFightMonsters(8, 16) == 16);
        CHECK(Server::worldFightMonsters(8, 12) == 12);
        CHECK(Server::worldFightMonsters(4, 16) == 16);
        CHECK(Server::worldFightMonsters(3, 16) == 15);   // 3 players and the game's 12 AIs
        CHECK(Server::worldFightMonsters(2, 16) == 14);
        CHECK(Server::worldFightMonsters(1, 16) == 13);
        CHECK(Server::worldFightMonsters(8, 4) == 8);     // never fewer than the seats
    }

    // a build without the big-fight tables refuses a list past 8, so a world with more needs its build pinned to one that has them
    TEST(world_with_more_than_eight_monsters_needs_its_build_pinned)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldMonsters = 16;
        cfg.log = false;
        Server unpinned(cfg);
        std::string err;
        CHECK(!unpinned.start(err));
        CHECK(err.find("--world-build") != std::string::npos);
        cfg.worldBuild = "b1";
        cfg.port = freePort();
        Server pinned(cfg);
        CHECK(pinned.start(err));
    }

    // more than 8 players is a world setting: a build of 16 controllers and the big-fight tables (pinned) and its own seats; lobbies
    // stay at 8
    TEST(players_past_eight_need_the_world_with_its_build_pinned)
    {
        CHECK(Server::kMaxLobbyPlayers == 8);
        ServerConfig cfg = testConfig();
        cfg.maxPlayers = 16;
        cfg.log = false;
        std::string err;
        Server noWorld(cfg);
        CHECK(!noWorld.start(err) && err.find("--world") != std::string::npos);
        cfg.world = true;
        cfg.port = freePort();
        Server unpinned(cfg);
        CHECK(!unpinned.start(err) && err.find("--world-build") != std::string::npos);
        cfg.worldBuild = "b1";
        cfg.port = freePort();
        Server pinned(cfg);
        CHECK(pinned.start(err));
    }

    ServerConfig sixteenSeatWorld()
    {
        ServerConfig c = worldConfig();
        c.maxPlayers = 16;
        c.worldBuild = "b1";
        return c;
    }

    TEST(world_with_sixteen_seats_seats_sixteen_monsters)
    {
        ServerConfig cfg = sixteenSeatWorld();
        RunningServer rs(cfg);
        LineSocket s;
        CHECK(joinWorld(s, cfg.port, "P0", kWorldPicks[0]) == "JOINED WRLD");
        const auto m = worldMatch(s);
        CHECK(m.at("players") == "16" && m.at("you") == "0");
        CHECK(m.at("bots") == "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15");
        CHECK(splitList(m.at("names")).size() == 16u);
        const std::vector<std::string> monsters = splitList(m.at("monsters"));
        CHECK(monsters.size() == 16u);
        std::map<int, int> perSpecies;
        for (const std::string &x : monsters)
            ++perSpecies[std::atoi(x.c_str())];
        for (const auto &kv : perSpecies)
            CHECK(wotm_monsters::playable(kv.first) && kv.second <= wotm_monsters::kMaxOfOne);
        // bots take the lowest species nobody holds, then, past the ten, the least used one (the lowest on a tie)
        CHECK(m.at("monsters") == "1,2,3,4,5,7,8,9,10,11,1,2,3,4,5,7");
    }

    TEST(world_with_sixteen_seats_is_full_at_sixteen_humans)
    {
        ServerConfig cfg = sixteenSeatWorld();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> ms;
        for (int i = 0; i < 16; ++i)
        {
            ms.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*ms.back(), cfg.port, "P" + std::to_string(i), kWorldPicks[i % 8]) == "JOINED WRLD");
        }
        for (auto &s : ms)   // sixteen take every seat: the fight starts without waiting for the countdown
        {
            const auto m = worldMatch(*s);
            CHECK(m.at("players") == "16" && m.at("bots").empty());
        }
        LineSocket late;
        CHECK(joinWorld(late, cfg.port, "Nina", 10).rfind("ERROR world-full all 16 places", 0) == 0u);
    }

    TEST(world_with_sixteen_seats_seats_nine_humans_before_the_bots)
    {
        ServerConfig cfg = sixteenSeatWorld();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        const Due due = worldMatchDue(cfg);
        std::vector<std::unique_ptr<LineSocket>> ms;
        for (int i = 0; i < 9; ++i)
        {
            ms.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*ms.back(), cfg.port, "P" + std::to_string(i), kWorldPicks[i % 8]) == "JOINED WRLD");
        }
        std::set<std::string> yous;
        for (auto &s : ms)
        {
            const auto m = worldMatch(*s, due);
            CHECK(m.at("players") == "16");
            CHECK(m.at("bots") == "9,10,11,12,13,14,15");
            yous.insert(m.at("you"));
        }
        CHECK(yous == (std::set<std::string>{"0", "1", "2", "3", "4", "5", "6", "7", "8"}));
    }

    TEST(lobbies_stay_at_eight_players_in_a_server_of_sixteen)
    {
        ServerConfig cfg = sixteenSeatWorld();
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LobbyClient>> cs;
        std::string err, code;
        for (int i = 0; i < 9; ++i)
        {
            cs.push_back(std::make_unique<LobbyClient>());
            CHECK(cs.back()->connect("127.0.0.1", cfg.port, "b1", err));
            if (i == 0)
                code = cs.back()->create("Sala", "P0", "3", "", err);
            else if (i < 8)
                CHECK(cs.back()->join(code, "P" + std::to_string(i), std::to_string(kWorldPicks[i]), "", err));
            else
                CHECK(!cs.back()->join(code, "P8", "10", "", err) && err.find("lobby is full") != std::string::npos);
        }
    }

    TEST(world_with_four_seats_at_the_default_setting_adds_no_monster)
    {
        ServerConfig cfg = worldConfig();
        cfg.maxPlayers = 4;
        RunningServer rs(cfg);
        LineSocket s;
        CHECK(joinWorld(s, cfg.port, "P0", kWorldPicks[0]) == "JOINED WRLD");
        const auto m = worldMatch(s);
        CHECK(m.at("players") == "4");
        CHECK(splitList(m.at("monsters")).size() == 4u);
    }

    TEST(world_with_two_seats_and_sixteen_monsters_holds_the_fourteen_the_game_can)
    {
        ServerConfig cfg = worldConfig();
        cfg.maxPlayers = 2;
        cfg.worldMonsters = 16;
        cfg.worldBuild = "b1";
        RunningServer rs(cfg);
        LineSocket s;
        CHECK(joinWorld(s, cfg.port, "P0", kWorldPicks[0]) == "JOINED WRLD");
        const auto m = worldMatch(s);
        CHECK(m.at("players") == "2");
        CHECK(splitList(m.at("monsters")).size() == 14u);
    }

    TEST(world_least_used_species_takes_the_lowest_of_a_tie_and_none_once_each_has_four)
    {
        CHECK(Server::leastUsedSpecies({}) == 1);
        CHECK(Server::leastUsedSpecies({"1", "2"}) == 3);
        CHECK(Server::leastUsedSpecies({"1", "1", "2"}) == 3);
        std::vector<std::string> full;
        for (int species = 1; species < 16; ++species)
            if (wotm_monsters::playable(species))
                for (int k = 0; k < wotm_monsters::kMaxOfOne; ++k)
                    full.push_back(std::to_string(species));
        CHECK(Server::leastUsedSpecies(full) == 0);
        full.pop_back();
        CHECK(Server::leastUsedSpecies(full) == std::atoi(full.back().c_str()));
    }

    TEST(world_with_eight_seated_starts_without_waiting_for_the_countdown)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> ms;
        for (int i = 0; i < 8; ++i)
        {
            ms.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*ms.back(), cfg.port, "P" + std::to_string(i), kWorldPicks[i]) == "JOINED WRLD");
        }
        for (auto &s : ms)
        {
            // no bot seat, yet a world fight with drop-in all the same: an empty bots= turns it on in every game (a seat of 5 to 8 that
            // is left goes to a bot, and a member can send its state)
            const auto mm = worldMatch(*s);
            CHECK(mm.at("players") == "8" && mm.count("bots") == 1u && mm.at("bots").empty());
        }
    }

    TEST(world_with_every_seat_held_by_a_human_is_full)
    {
        ServerConfig full = worldConfig();
        full.worldStartWaitMs = 600000;
        RunningServer rf(full);
        std::vector<std::unique_ptr<LineSocket>> ms;
        for (int i = 0; i < 8; ++i)
        {
            ms.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*ms.back(), full.port, "P" + std::to_string(i), kWorldPicks[i]) == "JOINED WRLD");
        }
        LineSocket nine;
        CHECK(joinWorld(nine, full.port, "Nina", 10).rfind("ERROR world-full", 0) == 0u);
    }

    TEST(proto_seat_list_reads_the_bots_field)
    {
        CHECK(p::seatList("1,3,7", 8) == std::vector<bool>({false, true, false, true, false, false, false, true}));
        CHECK(p::seatList("", 3) == std::vector<bool>(3, false));
        CHECK(p::seatList("0,9,x,-1,2", 3) == std::vector<bool>({true, false, true}));   // out of range or not a number: left out
    }

    // a member that starts a world fight alone runs on: the server makes the bot seats' inputs (bot-marked), never drops them, and
    // never makes anyone wait for them
    TEST(world_bot_seats_get_bot_inputs_and_never_hold_the_fight)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        Member ana;
        CHECK(joinWorld(ana.socket, cfg.port, "Ana", 3) == "JOINED WRLD");
        ana.match = worldMatch(ana.socket);
        ClientConfig c = clientFor(cfg.port, ana);
        c.bots = p::seatList(ana.match.at("bots"), 8);
        MatchClient a;
        std::string err;
        CHECK(a.start(c, err) && waitStartedRunning(a, 5000));
        const uint32_t d = a.delay();
        for (uint32_t f = 0; f < 90; ++f)
            a.pushLocal(f + d, pressed(static_cast<uint16_t>(f)));
        bool all = true, bots = true, own = true;
        for (uint32_t f = 0; f < 90 + d && all; ++f)
        {
            all = waitFrameRunning(a, f, 3000);
            own = own && !a.input(0, f).bot();
            for (int k = 1; k < 8; ++k)
                bots = bots && a.input(k, f).bot();
        }
        CHECK(all && bots && own);
        for (int k = 1; k < 8; ++k)
            CHECK(a.dropFrame(k) == 0xFFFFFFFFu);
    }

    // a player can't make its own seat look like a bot: the server takes the mark off a member's inputs
    TEST(world_a_members_inputs_never_carry_the_bot_mark)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        const Due due = worldMatchDue(cfg);
        Member ana, bia;
        CHECK(joinWorld(ana.socket, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(bia.socket, cfg.port, "Bia", 1) == "JOINED WRLD");
        ana.match = worldMatch(ana.socket, due);
        bia.match = worldMatch(bia.socket, due);
        ClientConfig ca = clientFor(cfg.port, ana), cb = clientFor(cfg.port, bia);
        ca.bots = cb.bots = p::seatList(ana.match.at("bots"), 8);
        MatchClient a, b;
        std::string err;
        CHECK(a.start(ca, err) && b.start(cb, err));
        CHECK(waitStartedRunning(a, 5000) && waitStartedRunning(b, 5000));
        const uint32_t d = b.delay();
        PadState sneaky = pressed(0x20);
        sneaky.cam = PadState::kBotMark | 1u;
        b.pushLocal(d, sneaky);
        a.pushLocal(d, pressed(0x40));
        CHECK(waitFrameRunning(a, d, 3000));
        CHECK(!a.input(1, d).bot() && a.input(1, d).buttons == sneaky.buttons);
    }

    // a mid-fight joiner takes a bot's seat among 5 to 8 (the one whose species it picked, else the lowest free one) and boots the
    // fight's own MATCH line (same seed, monsters and bots) with join=1, its seat and a token of its own; once 5 to 8 are all taken
    // the world is busy (seats 1 to 4 are the game's player seats, which can't change hands in a fight)
    TEST(world_mid_fight_joiner_reserves_a_bot_seat_with_the_fights_match_line)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto fight = worldMatch(a);
        const std::vector<std::string> species = splitList(fight.at("monsters"));
        CHECK(species.size() == 8u);
        LineSocket b, c, d, e, f;
        CHECK(joinWorld(b, cfg.port, "Bia", std::atoi(species[6].c_str())) == "JOINED WRLD");
        const auto mb = worldMatch(b);
        CHECK(mb.count("join") && mb.at("join") == "1" && mb.at("you") == "6");
        CHECK(mb.at("seed") == fight.at("seed") && mb.at("monsters") == fight.at("monsters") && mb.at("bots") == fight.at("bots"));
        CHECK(mb.at("stage") == "9" && mb.at("step") == fight.at("step") && mb.at("players") == "8");
        CHECK(!mb.at("token").empty() && mb.at("token") != fight.at("token"));
        CHECK(splitList(mb.at("names"))[6] == "Bia");
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(worldMatch(c).at("you") == "4");
        CHECK(joinWorld(d, cfg.port, "Duda", 10) == "JOINED WRLD");
        CHECK(worldMatch(d).at("you") == "5");
        CHECK(joinWorld(e, cfg.port, "Edu", 10) == "JOINED WRLD");
        CHECK(worldMatch(e).at("you") == "7");
        CHECK(joinWorld(f, cfg.port, "Fabi", 10).rfind("ERROR world-busy", 0) == 0u);
    }

    // drop-in is wire level 4 (docs/ONLINE.md "Wire versions"): a world fight with a member below it (level 3, which knows HOLD lines
    // and nothing newer) is seated as before (the humans only, no bots= or join= for a client that doesn't know them) and takes
    // nobody mid-fight; a joiner below it is not taken either
    TEST(world_drop_in_needs_wire_level_four)
    {
        CHECK(p::kWireDropIn == 4 && p::kWire >= p::kWireDropIn);
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        hello(a, cfg.port, "b1", "wire=3");
        a.sendLine("JOIN WRLD Ana 3");
        CHECK(readUntil(a, "JOINED") == "JOINED WRLD");
        const auto old = worldMatch(a);
        CHECK(old.at("players") == "1" && old.count("bots") == 0u);
        CHECK(joinWorld(b, cfg.port, "Bia", 10).rfind("ERROR world-busy", 0) == 0u);

        ServerConfig cfg2 = worldConfig();
        RunningServer rs2(cfg2);
        LineSocket c, d;
        CHECK(joinWorld(c, cfg2.port, "Caio", 3) == "JOINED WRLD");
        CHECK(worldMatch(c).at("players") == "8");
        hello(d, cfg2.port, "b1", "wire=3");
        d.sendLine("JOIN WRLD Duda 10");
        CHECK(readUntil(d, "").rfind("ERROR world-busy", 0) == 0u);
    }

    // a world fight without drop-in (a member below wire level 4) has no bots: a player of seats 5 to 8 that leaves is neutral from its
    // drop frame, as in any match, and its seat gets no bot inputs
    TEST(world_fight_below_wire_four_drops_a_player_of_seats_five_to_eight)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        const Due due = worldMatchDue(cfg);
        std::vector<std::unique_ptr<LineSocket>> lobby;
        for (int i = 0; i < 5; ++i)
        {
            lobby.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*lobby.back(), cfg.port, "P" + std::to_string(i), kWorldPicks[i], "b1", i == 0 ? "wire=3" : "") == "JOINED WRLD");
        }
        MatchClient c[5];
        std::string err;
        for (int i = 0; i < 5; ++i)
        {
            Member m;
            m.match = worldMatch(*lobby[static_cast<size_t>(i)], due);
            CHECK(m.match.at("players") == "5" && m.match.count("bots") == 0u);
            CHECK(c[i].start(clientFor(cfg.port, m), err));
        }
        for (MatchClient &x : c)
            CHECK(waitStartedRunning(x, 5000));
        c[4].stop();
        for (int i = 0; i < 400 && c[0].dropFrame(4) == 0xFFFFFFFFu; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(c[0].dropFrame(4) != 0xFFFFFFFFu);
    }

    // a joiner that leaves the world before it reached the fight gives the seat back: the next joiner gets it
    TEST(world_joiner_that_leaves_before_reaching_the_fight_frees_its_seat)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "MATCH").size() > 0u);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        CHECK(worldMatch(b).at("you") == "4");
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        const auto mc = worldMatch(c);
        CHECK(mc.at("you") == "4" && splitList(mc.at("names"))[4] == "Caio");
    }

    // A member of a world fight playing on its own thread: a sample a frame (`pace` apart), and when the server asks it for the state it
    // sends `state` as saved at the first frame it reaches at or after the one asked. `waits` collects how long each frame waited for
    // its inputs (ms), which is how long the room was held up
    // A joiner (`joiner`) first waits for the state, then runs the frames from its frame without pacing until it is within a few
    // frames of the newest it has, says ready, and plays its seat once the takeover comes. Every member sends a state hash every 16
    // frames, computed from the frame alone (`hashSalt` makes it differ: a joiner whose state went wrong)
    struct WorldMember
    {
        MatchClient client;
        std::vector<uint8_t> state;
        std::chrono::milliseconds pace{5};
        std::chrono::milliseconds period{0};   // nonzero: a frame every this long from play() on, in place of `pace` (a game at a fixed rate)
        std::chrono::milliseconds answerDelay{0};   // a slow upload: the state saved at the frame asked reaches the server this much later
        // a slow uplink that the upload fills: its game sends nothing (no proposals) for this long before the state goes, as a page's
        // inputs wait behind the state's bytes on its one connection
        std::chrono::milliseconds answerStall{0};
        std::chrono::milliseconds firstFrameDelay{0};   // a page whose first fight frame takes this long to draw (software GL)
        std::chrono::milliseconds loadDelay{0};         // a joiner that takes this long to load before it restores the state
        std::chrono::milliseconds takeoverDelay{0};     // and this long to draw its first frame of its own seat
        bool joiner = false;
        std::atomic<bool> answerAsks{true};   // false: it never answers an ask for the state (set before or while it plays)
        uint32_t ahead = 0;                   // frames it runs past its confirmed inputs, as a member with rollback does within its window
        std::atomic<uint32_t> askSeenAt{MatchClient::kNoFrame};   // its frame when it first saw the server's ask
        std::atomic<bool> sendHashes{true};   // false: none after its takeover (the test sends them)
        std::atomic<bool> noHashes{false};    // true: none at all, as a client dodging the check would
        uint32_t hashLate = 0;                // it sends each frame's hash this many frames later, as a game that trails the room would
        std::atomic<bool> idle{false};        // true: it sends the neutral pad, as a tab nobody plays in does
        uint64_t hashSalt = 0;
        std::atomic<uint32_t> wrongAt{MatchClient::kNoFrame};   // its hash of this frame differs: its state went wrong there once
        std::atomic<uint32_t> wrongFrom{MatchClient::kNoFrame};   // and every hash of a frame from this one differs (a state gone wrong)
        std::atomic<uint32_t> frame{0};
        std::atomic<bool> stop{false}, failed{false}, saidReady{false};
        std::atomic<int> answered{0};   // asks it sent its state for
        std::atomic<uint32_t> snapshotFrame{MatchClient::kNoFrame};
        std::vector<double> waits;
        std::mutex mu;
        std::map<uint32_t, std::vector<PadState>> ran;   // every seat's input of each frame it ran
        std::thread thread;
        std::thread answer;

        static constexpr uint32_t kHashEvery = 16, kReadyWithin = 6;
        uint64_t hashOf(uint32_t f) const { return (f + 1ull) * 0x9E3779B97F4A7C15ull + hashSalt + (f == wrongAt || f >= wrongFrom ? 1u : 0u); }

        // waits up to 3 s for the member to have run the frame (empty if it never does)
        std::vector<PadState> inputsOf(uint32_t f)
        {
            for (int i = 0; i < 600; ++i)
            {
                {
                    std::lock_guard<std::mutex> lk(mu);
                    if (const auto it = ran.find(f); it != ran.end())
                        return it->second;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return {};
        }

        void play()
        {
            thread = std::thread([this] {
                auto pauseFor = [this](std::chrono::milliseconds ms) {   // (a halt ends it)
                    for (const auto until = std::chrono::steady_clock::now() + ms; !stop && std::chrono::steady_clock::now() < until;)
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                };
                bool tookOver = false;
                const auto started = std::chrono::steady_clock::now();
                uint32_t paced = 0;
                bool wasCatchingUp = true;   // a joiner starts behind: its first time out of catching up says ready
                if (joiner)
                {
                    pauseFor(loadDelay);
                    std::vector<uint8_t> got;
                    uint32_t from = 0;
                    while (!stop && !client.snapshot(got, from))
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    client.restored(from);   // as the game does once it has restored the state
                    frame = from;
                    snapshotFrame = from;
                }
                while (!stop)
                {
                    client.pushSample(idle ? PadState{} : pressed(static_cast<uint16_t>(frame.load() & 0xFF)));
                    const uint32_t asked = client.snapshotAsked();
                    if (asked != MatchClient::kNoFrame && askSeenAt == MatchClient::kNoFrame)
                        askSeenAt = frame.load();
                    if (answerAsks && asked != MatchClient::kNoFrame && frame == asked)
                    {
                        pauseFor(answerStall);
                        if (answerDelay.count() == 0)
                            client.sendSnapshot(frame, state);
                        else
                        {
                            if (answer.joinable())
                                answer.join();
                            answer = std::thread([this, f = frame.load()] { std::this_thread::sleep_for(answerDelay); client.sendSnapshot(f, state); });
                        }
                        snapshotFrame = frame.load();
                        ++answered;
                    }
                    const auto t0 = std::chrono::steady_clock::now();
                    if (!waitFrameRunning(client, frame > ahead ? frame - ahead : 0u, 3000))
                    {
                        failed = true;
                        return;
                    }
                    waits.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        auto &v = ran[frame];
                        for (int k = 0; k < client.players(); ++k)
                            v.push_back(client.input(k, frame));
                    }
                    if (const uint32_t hf = frame - hashLate; !noHashes && (sendHashes || client.takeoverFrame() == MatchClient::kNoFrame) &&
                                                              frame >= hashLate && hf % kHashEvery == 0)
                        client.sendHash(hf, hashOf(hf));
                    const bool catchingUp = joiner && client.firstMissing() > frame + kReadyWithin;
                    // ready each time it has caught up, and again every 15 frames until seated, as the game does (wotm_dropin.inc catchUp,
                    // then the Ready phase): one that hovers at the catch-up line, as a joiner pacing with the room does, still says it
                    if (joiner && !catchingUp && client.takeoverFrame() == MatchClient::kNoFrame && (!saidReady || wasCatchingUp || frame % 15 == 0))
                    {
                        client.ready(frame);
                        saidReady = true;
                    }
                    wasCatchingUp = catchingUp;
                    ++frame;
                    if (frame == 1u)
                        pauseFor(firstFrameDelay);
                    if (joiner && !tookOver && client.takeoverFrame() != MatchClient::kNoFrame && frame > client.takeoverFrame())
                    {
                        tookOver = true;
                        pauseFor(takeoverDelay);
                    }
                    if (!catchingUp && period.count() > 0)
                        std::this_thread::sleep_until(started + period * ++paced);
                    else if (!catchingUp)
                        std::this_thread::sleep_for(pace);
                }
            });
        }
        void halt()
        {
            stop = true;
            if (thread.joinable())
                thread.join();
            if (answer.joinable())
                answer.join();
        }
        ~WorldMember() { halt(); }
    };

    // a world member whose lobby connection `a` is in the world: plays the fight on its own thread once its MATCH line comes (`idle`:
    // it sends the neutral pad from the start)
    std::unique_ptr<WorldMember> playWorldMember(const ServerConfig &cfg, LineSocket &a, std::map<std::string, std::string> &fight,
                                                 std::chrono::milliseconds answerDelay = {}, size_t stateBytes = 100000, bool idle = false)
    {
        fight = worldMatch(a, worldMatchDue(cfg));
        Member ana;
        ana.match = fight;
        ClientConfig c = clientFor(cfg.port, ana);
        c.bots = p::seatList(matchField(fight, "bots"), 8);
        auto m = std::make_unique<WorldMember>();
        m->state = stateLike(stateBytes);   // packs to about a third of its size, so its transfer still takes the wire a while
        m->answerDelay = answerDelay;
        m->idle = idle;
        std::string err;
        CHECK(m->client.start(c, err) && waitStartedRunning(m->client, 5000));
        m->play();
        return m;
    }

    // starts a world fight with one member, Ana, playing on its own thread; `a` is her lobby connection
    std::unique_ptr<WorldMember> startWorldFight(const ServerConfig &cfg, LineSocket &a, std::map<std::string, std::string> &fight,
                                                 std::chrono::milliseconds answerDelay = {}, size_t stateBytes = 100000)
    {
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        return playWorldMember(cfg, a, fight, answerDelay, stateBytes);
    }

    // the late joiner's client for the MATCH line it got
    ClientConfig joinerConfig(const ServerConfig &cfg, const std::map<std::string, std::string> &match)
    {
        Member j;
        j.match = match;
        ClientConfig c = clientFor(cfg.port, j);
        c.bots = p::seatList(matchField(match, "bots"), 8);
        c.lateJoin = matchField(match, "join") == "1";
        return c;
    }

    // a late joiner through the lobby (JOIN WRLD mid-fight) that plays its seat on its own thread; `s` is its lobby connection;
    // `before` sets it up before it plays
    std::unique_ptr<WorldMember> startJoiner(const ServerConfig &cfg, LineSocket &s, const std::string &name, uint64_t hashSalt = 0,
                                             bool sendHashes = true, const std::function<void(WorldMember &)> &before = {})
    {
        // a refused JOIN (world-busy, world-full...) says why, instead of a wait for a MATCH line that never comes
        if (const std::string joined = joinWorld(s, cfg.port, name, 10); joined != "JOINED WRLD")
            throw std::runtime_error(name + "'s JOIN was refused: " + joined);
        const auto match = worldMatch(s, worldMatchDue(cfg));
        auto j = std::make_unique<WorldMember>();
        j->joiner = true;
        j->hashSalt = hashSalt;
        j->sendHashes = sendHashes;
        std::string err;
        CHECK(match.count("join") && j->client.start(joinerConfig(cfg, match), err) && waitStartedRunning(j->client, 5000));
        if (before)
            before(*j);
        j->play();
        return j;
    }

    // waits up to `ms` for a condition
    template <class F> bool waitFor(F done, int ms = 5000)
    {
        for (int i = 0; i < ms / 5; ++i)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return done();
    }

    // waits for `done` while `progress` (a value that moves while the thing waited on goes on: a fight's frame) keeps moving: false once
    // it has not moved for `stuckMs`, or after `capMs` in all, both of the time this process runs (RunDeadline). For a wait on a fight's
    // pace, which is the machine's: a loaded or emulated machine runs it slower than real time, and a wall-clock budget fails a test
    // that is only slow (#573)
    template <class F, class P> bool waitProgressing(F done, P progress, int stuckMs = 5000, int capMs = 120000)
    {
        const RunDeadline cap(capMs);
        RunDeadline stuck(stuckMs);
        auto last = progress();
        while (!done())
        {
            const auto now = progress();
            if (now != last)
                last = now, stuck = RunDeadline(stuckMs);
            else if (stuck.passed())
                return done();   // (it may have come true while it was being given up on, as waitFor's last look)
            if (cap.passed())
                return done();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }

    // waits up to `ms` for the joiner's whole snapshot
    bool waitSnapshot(MatchClient &c, std::vector<uint8_t> &bytes, uint32_t &frame, int ms = 5000)
    {
        for (int i = 0; i < ms / 5; ++i)
        {
            if (c.snapshot(bytes, frame))
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // the joiner reaches the fight: a member saves its state at the frame the server asks for, the server relays it, and the joiner
    // gets every seat's inputs from that frame on (its own seat's are still the bot's) and runs the same frames as the member
    TEST(world_joiner_gets_a_members_state_and_the_inputs_from_its_frame)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        const auto mb = worldMatch(b);
        MatchClient j;
        std::string err;
        CHECK(j.start(joinerConfig(cfg, mb), err) && waitStartedRunning(j, 5000));
        CHECK(j.localPlayer() == 4);
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(waitSnapshot(j, got, from));
        CHECK(got == ana->state && from == ana->snapshotFrame.load() && from > 0u);
        // until its game has restored the state, the joiner's timeline keeps the fight's neutral first frames, which its game runs to
        // reach its first frame (a bot seat's are bot inputs there, as on every member); the timeline starts at the state's frame then
        CHECK(j.input(4, 0).bot() && j.input(1, 0).bot() && !j.input(0, 0).bot());
        CHECK(j.firstMissing() < from);
        j.restored(from);
        CHECK(j.firstMissing() > from);
        bool all = true, same = true, ownIsBot = true;
        for (uint32_t f = from; f < from + 40 && all; ++f)
        {
            all = waitFrameRunning(j, f, 3000);
            ownIsBot = ownIsBot && j.input(4, f).bot();
            const std::vector<PadState> want = ana->inputsOf(f);
            for (int k = 0; k < 8 && all; ++k)
                if (same && (want.size() != 8u || j.input(k, f) != want[static_cast<size_t>(k)]))
                {
                    same = false;
                    std::printf("  first difference: frame %u (from %u) seat %d: joiner %04x/%04x, member %zu %04x/%04x\n", f, from, k, j.input(k, f).buttons,
                                j.input(k, f).cam, want.size(), want.empty() ? 0 : want[static_cast<size_t>(k)].buttons,
                                want.empty() ? 0 : want[static_cast<size_t>(k)].cam);
                }
        }
        CHECK(all);
        CHECK(same);
        CHECK(ownIsBot);
        CHECK(!ana->failed);
    }

    // the longest a member waited for its inputs on frames [from, to)
    double longestWait(WorldMember &m, uint32_t from, uint32_t to)
    {
        double most = 0;
        for (uint32_t f = from; f < to && f < m.waits.size(); ++f)
            most = std::max(most, m.waits[f]);
        return most;
    }

    // the joiner catches up on its own, says ready, and its seat becomes its own at a frame every member sees the same way: the
    // bot's inputs before it, the joiner's after. The room never waits for the joiner while it catches up
    TEST(world_joiner_takes_its_seat_over_at_one_frame_for_everyone)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const uint32_t joinedAt = ana->frame;
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }));
        const uint32_t from = bia->snapshotFrame, t = bia->client.takeoverFrame();
        CHECK(waitFor([&] { return ana->frame > t + 30 && bia->frame > t + 30; }));
        ana->halt();
        bia->halt();
        CHECK(!ana->failed && !bia->failed);
        CHECK(t > from && from >= joinedAt);
        bool botBefore = true, ownAfter = true, same = true;
        for (uint32_t f = from; f < t + 30; ++f)
        {
            const std::vector<PadState> x = ana->inputsOf(f), y = bia->inputsOf(f);
            same = same && x == y && x.size() == 8u;
            if (x.size() == 8u)
                (f < t ? botBefore : ownAfter) = (f < t ? botBefore : ownAfter) && (f < t) == x[4].bot();
        }
        CHECK(same && botBefore && ownAfter);
        CHECK(longestWait(*ana, joinedAt, t) < 100.0);   // nobody waited on the joiner before its seat was its own
        CHECK(ana->client.dropFrame(4) == 0xFFFFFFFFu);
    }

    // a joiner that leaves after the takeover gives its seat back to the bot: the server's bot inputs carry on, no member hears of a drop
    // a seat's next holder is not in the background because its last holder left while it was: the others hear the seat is back
    TEST(world_joiner_is_not_away_for_its_seats_last_holder)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        const int seat = bia->client.localPlayer();
        bia->client.setAway(true);
        CHECK(waitFor([&] { return ana->client.away(seat); }));
        bia->halt();
        bia->client.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(cy->client.localPlayer() == seat && waitFor([&] { return !ana->client.away(seat); }));
        CHECK(!ana->failed && !cy->failed);
    }

    TEST(world_joiner_leaving_hands_its_seat_back_to_the_bot)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame && bia->frame > bia->client.takeoverFrame() + 10; }));
        const uint32_t t = bia->client.takeoverFrame();
        bia->halt();
        bia->client.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        const uint32_t left = ana->frame;
        CHECK(waitFor([&] { return ana->frame > left + 60; }));
        ana->halt();
        CHECK(!ana->failed && ana->client.dropFrame(4) == 0xFFFFFFFFu);
        CHECK(!ana->inputsOf(t).empty() && !ana->inputsOf(t)[4].bot());
        CHECK(ana->inputsOf(left + 60)[4].bot());
    }

    // a joiner whose state hashes differ from the room's is refused and its seat goes back to the bot; the room plays on, no desync
    TEST(world_joiner_whose_state_differs_is_refused_and_the_room_plays_on)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia", 1);
        CHECK(waitFor([&] { return bia->client.status() == Status::Rejected; }));
        CHECK(bia->client.message().find("state") != std::string::npos);
        const uint32_t after = ana->frame;
        CHECK(waitFor([&] { return ana->frame > after + 60; }));
        ana->halt();
        CHECK(!ana->failed && ana->client.status() == Status::Running && ana->client.desyncFrame() == 0xFFFFFFFFu);
        CHECK(ana->inputsOf(after + 60)[4].bot());
    }

    // a donor that never sends the state is left out after snapshotTimeoutMs, and the transfer starts over with the members left
    TEST(world_donor_that_never_sends_the_state_is_replaced)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        cfg.snapshotTimeoutMs = 500;
        RunningServer rs(cfg);
        const Due due = worldMatchDue(cfg);
        LineSocket a, c, b;
        Member ana, caio;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(c, cfg.port, "Caio", 1, "b1", "hz=30") == "JOINED WRLD");
        ana.match = worldMatch(a, due);
        caio.match = worldMatch(c, due);
        WorldMember am, cm;
        am.answerAsks = false;   // asked with the other, never answers: the transfer starts over without it
        cm.state.assign(5000, 0x42);
        ClientConfig ca = clientFor(cfg.port, ana), cc = clientFor(cfg.port, caio);
        ca.bots = cc.bots = p::seatList(ana.match.at("bots"), 8);
        std::string err;
        CHECK(am.client.start(ca, err) && cm.client.start(cc, err));
        CHECK(waitStartedRunning(am.client, 5000) && waitStartedRunning(cm.client, 5000));
        am.play();
        cm.play();
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->snapshotFrame != MatchClient::kNoFrame; }));
        std::vector<uint8_t> got;
        uint32_t frame = 0;
        CHECK(bia->client.snapshot(got, frame) && got == cm.state && frame == cm.snapshotFrame.load());
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }));
    }

    // in a slow room (here 4 frames a second) a donor reaches the frame asked after snapshotTimeoutMs: the time it has counts from
    // when the room's inputs reach that frame, so it is not taken for one that failed
    TEST(world_donor_in_a_slow_room_gets_its_time_from_the_frame_asked)
    {
        ServerConfig cfg = worldConfig();
        cfg.snapshotTimeoutMs = 1000;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        ana->pace = std::chrono::milliseconds(250);   // the frame asked is 5 or more ahead: over 1.25 s from the ask
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->snapshotFrame != MatchClient::kNoFrame; }, 10000));
        CHECK(bia->client.status() == Status::Running && ana->answered == 1);
    }

    // a world fight of `states.size()` members (Ana, Bia, ...) playing on their own threads, each answering an ask with its state
    struct WorldRoom
    {
        std::vector<std::unique_ptr<LineSocket>> lobby;
        std::vector<std::unique_ptr<WorldMember>> members;
    };
    // `phones`: members whose HELLO says hz=30 (a phone: picked as a donor after the desktops)
    std::unique_ptr<WorldRoom> startWorldRoom(const ServerConfig &cfg, const std::vector<std::vector<uint8_t>> &states, const std::vector<bool> &phones = {})
    {
        static const char *const kNames[] = {"Ana", "Bia", "Caio", "Duda"};
        auto r = std::make_unique<WorldRoom>();
        std::vector<std::map<std::string, std::string>> matches;
        const Due due = worldMatchDue(cfg);
        for (size_t i = 0; i < states.size(); ++i)
        {
            r->lobby.push_back(std::make_unique<LineSocket>());
            const bool phone = i < phones.size() && phones[i];
            CHECK(joinWorld(*r->lobby.back(), cfg.port, kNames[i], kWorldPicks[i], "b1", phone ? "hz=30" : "") == "JOINED WRLD");
        }
        for (size_t i = 0; i < states.size(); ++i)
        {
            Member m;
            m.match = worldMatch(*r->lobby[i], due);
            ClientConfig c = clientFor(cfg.port, m);
            c.bots = p::seatList(matchField(m.match, "bots"), 8);
            r->members.push_back(std::make_unique<WorldMember>());
            r->members.back()->state = states[i];
            std::string err;
            CHECK(r->members.back()->client.start(c, err));
        }
        for (auto &m : r->members)
            CHECK(waitStartedRunning(m->client, 5000));
        for (auto &m : r->members)
            m->play();
        return r;
    }

    // a room whose MATCH comes later than one line read waits (5 s: a world start wait of 1.5 s on a machine at load 127) still starts:
    // the harness waits for MATCH as long as the world takes to start, plus that margin
    TEST(world_room_starts_when_its_match_comes_late)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 6000;
        RunningServer rs(cfg);
        const std::vector<uint8_t> state(1000, 0x37);
        auto room = startWorldRoom(cfg, {state, state});
        CHECK(room->members.size() == 2u &&
              waitFor([&] { return room->members[0]->frame > 30u && room->members[1]->frame > 30u; }));
    }

    // a MATCH that never comes by its due time stops the test with that reason (worldMatch throws), instead of an empty line read on
    TEST(world_match_that_never_comes_is_named)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;   // the room waits to fill: no MATCH for a long while
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto started = std::chrono::steady_clock::now();
        std::string why;
        try
        {
            worldMatch(a, RunDeadline(200));
        }
        catch (const std::runtime_error &e)
        {
            why = e.what();
        }
        CHECK(why.rfind("no MATCH line within", 0) == 0 && std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    }

    // with two members, both are asked for the state at the same frame and the joiner gets it only when their bytes agree
    TEST(world_two_members_agree_on_the_state_before_a_joiner_gets_it)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        const std::vector<uint8_t> state(70000, 0x37);
        auto room = startWorldRoom(cfg, {state, state});
        LineSocket b;
        auto joiner = startJoiner(cfg, b, "Eva");
        CHECK(waitFor([&] { return joiner->client.takeoverFrame() != MatchClient::kNoFrame; }));
        std::vector<uint8_t> got;
        uint32_t frame = 0;
        CHECK(joiner->client.snapshot(got, frame) && got == state);
        CHECK(room->members[0]->answered == 1 && room->members[1]->answered == 1);
        CHECK(room->members[0]->snapshotFrame.load() == frame && room->members[1]->snapshotFrame.load() == frame);
    }

    // a member of seats 1 to 4 that left is neutral from its drop frame: a later joiner hears of the drop too, so its timeline doesn't
    // wait for that seat's inputs, and it takes its seat
    TEST(world_joiner_after_a_member_left_hears_of_the_drop)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        const std::vector<uint8_t> state(70000, 0x37);
        auto room = startWorldRoom(cfg, {state, state});
        CHECK(waitFor([&] { return room->members[1]->frame > 60; }));
        room->members[1]->halt();
        room->members[1]->client.stop();
        CHECK(waitFor([&] { return room->members[0]->client.dropFrame(1) != 0xFFFFFFFFu; }));
        const uint32_t dropped = room->members[0]->client.dropFrame(1);
        CHECK(waitFor([&] { return room->members[0]->frame > dropped + 60; }));
        LineSocket b;
        auto joiner = startJoiner(cfg, b, "Eva");
        CHECK(waitFor([&] { return joiner->client.takeoverFrame() != MatchClient::kNoFrame; }));
        CHECK(joiner->client.dropFrame(1) == dropped);
        CHECK(!room->members[0]->failed);
    }

    // two members whose states differ: nobody can tell which is right, so the joiner is refused (the room plays on)
    TEST(world_two_members_that_disagree_refuse_the_joiner)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        std::vector<uint8_t> bad(70000, 0x37);
        bad[40000] = 0;
        auto room = startWorldRoom(cfg, {std::vector<uint8_t>(70000, 0x37), bad});
        LineSocket b;
        auto joiner = startJoiner(cfg, b, "Eva");
        CHECK(waitFor([&] { return joiner->client.status() == Status::Rejected; }));
        CHECK(joiner->client.message().find("disagree") != std::string::npos);
        std::vector<uint8_t> got;
        uint32_t frame = 0;
        CHECK(!joiner->client.snapshot(got, frame));
        const uint32_t now = room->members[0]->frame;
        CHECK(waitFor([&] { return room->members[0]->frame > now + 30 && room->members[1]->frame > now + 30; }));
        CHECK(!room->members[0]->failed && !room->members[1]->failed);
    }

    // three members, one whose state differs: the two that disagree are asked again with the third, and the joiner gets what two agree on
    TEST(world_majority_of_three_members_gives_the_joiner_its_state)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        const std::vector<uint8_t> good(70000, 0x37);
        std::vector<uint8_t> bad = good;
        bad[100] = 1;
        auto room = startWorldRoom(cfg, {good, bad, good}, {false, false, true});   // the two desktops are asked first
        LineSocket b;
        auto joiner = startJoiner(cfg, b, "Eva");
        CHECK(waitFor([&] { return joiner->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        std::vector<uint8_t> got;
        uint32_t frame = 0;
        CHECK(joiner->client.snapshot(got, frame) && got == good);
        CHECK(room->members[2]->answered >= 1);   // the third was asked once the first two disagreed
    }

    // a joiner that has not taken its seat over within dropInLimitMs is refused and the seat is the bot's for the next joiner
    TEST(world_joiner_that_never_catches_up_is_refused_and_frees_the_seat)
    {
        ServerConfig cfg = worldConfig();
        cfg.dropInLimitMs = 800;
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient slow;   // gets the state and never says ready
        std::string err;
        CHECK(slow.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(slow, 5000));
        CHECK(waitFor([&] { return slow.status() == Status::Rejected; }));
        CHECK(slow.message().find("catch up") != std::string::npos);
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(worldMatch(c).at("you") == "4");
        CHECK(!ana->failed);
    }

    // a bot's seat has no token: a match connection that brings none is refused and holds no seat, and the next joiner still gets it
    TEST(world_bot_seat_is_not_taken_with_an_empty_token)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        ClientConfig none = joinerConfig(cfg, fight);
        none.token.clear();
        MatchClient intruder;
        std::string err;
        CHECK(intruder.start(none, err));
        CHECK(waitFor([&] { return intruder.status() == Status::Rejected; }));
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(worldMatch(c).at("you") == "4");
        CHECK(!ana->failed);
    }

    // a joiner that leaves while the state asked for it is still on its way: the transfer is dropped, and the next joiner gets a state
    // of its own and runs every frame since with the inputs the members ran (the bots' bot-marked)
    TEST(world_joiner_after_one_that_left_mid_transfer_runs_the_rooms_inputs)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight, std::chrono::milliseconds(1500));
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient first;
        std::string err;
        CHECK(first.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(first, 5000));
        CHECK(waitFor([&] { return ana->snapshotFrame.load() != MatchClient::kNoFrame; }));
        const uint32_t asked = ana->snapshotFrame.load();
        first.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        CHECK(waitFor([&] { return ana->frame > asked + 60; }));
        auto caio = startJoiner(cfg, c, "Caio");
        CHECK(waitFor([&] { return caio->client.takeoverFrame() != MatchClient::kNoFrame; }));
        const uint32_t from = caio->snapshotFrame.load();
        CHECK(from > asked);
        const std::vector<PadState> got = caio->inputsOf(from + 10), want = ana->inputsOf(from + 10);
        CHECK(!got.empty() && got.size() == want.size());
        for (size_t k = 0; k < got.size() && k < want.size(); ++k)
            CHECK(got[k].bot() == want[k].bot() && got[k].buttons == want[k].buttons);
        CHECK(!ana->failed);
    }

    // a joiner says ready at the frame it has run to: far behind the room it is not seated (the room would wait for it), close to it it is
    TEST(world_joiner_ready_far_behind_the_room_is_not_seated_yet)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient j;
        std::string err;
        CHECK(j.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(j, 5000));
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return j.snapshot(state, from); }));
        CHECK(waitFor([&] { return ana->frame > from + 200; }));
        j.ready(from);   // still at the state's frame, 200 behind
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(j.takeoverFrame() == MatchClient::kNoFrame);
        // close to the room, and its state checked there (a hash of a frame the room agreed on): seated. As the game does, it says so
        // again (with a newer hash) every 15 of the room's frames until it is: the room may have run past kReadyLag before one arrives
        uint32_t saidAt = MatchClient::kNoFrame;
        CHECK(waitFor([&] {
            if (j.takeoverFrame() != MatchClient::kNoFrame)
                return true;
            if (const uint32_t now = ana->frame; saidAt == MatchClient::kNoFrame || now >= saidAt + 15u)
            {
                const uint32_t checked = (now / WorldMember::kHashEvery - 1u) * WorldMember::kHashEvery;
                j.sendHash(checked, ana->hashOf(checked));
                j.ready(now);
                saidAt = now;
            }
            return false;
        }));
        CHECK(!ana->failed);
    }

    // a joiner's word for its frame is not enough: one that says ready at a forged frame (here near the top of the counter) right after
    // it got the state, with no hash of the room's checked, is not seated
    TEST(world_joiner_with_a_forged_ready_is_not_seated)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient j;
        std::string err;
        CHECK(j.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(j, 5000));
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return j.snapshot(state, from); }));
        j.ready(0xFFFFFFF0u);
        j.ready(ana->frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(j.takeoverFrame() == MatchClient::kNoFrame);
        CHECK(!ana->failed);
    }

    // a joiner's checks count distinct frames: one agreed hash sent twice is one check, so the joiner is still checked, and a hash of
    // its that differs later refuses it alone (as a member it would have stopped the fight for everyone)
    TEST(world_joiner_sending_one_agreed_hash_twice_is_still_a_joiner)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia", 0, false);
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }));
        const uint32_t f = (bia->client.takeoverFrame() / WorldMember::kHashEvery + 1u) * WorldMember::kHashEvery;
        CHECK(waitFor([&] { return ana->frame > f + 2u * WorldMember::kHashEvery && bia->frame > f + 2u * WorldMember::kHashEvery; }));
        bia->client.sendHash(f, bia->hashOf(f));
        bia->client.sendHash(f, bia->hashOf(f));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        bia->client.sendHash(f + WorldMember::kHashEvery, 12345u);
        CHECK(waitFor([&] { return bia->client.status() == Status::Rejected; }));
        CHECK(!ana->failed && ana->client.status() == Status::Running);
    }

    // a seated joiner whose fight's last member leaves before its checks are done is the fight's only player: it is trusted (as a lone
    // member is) and can send its state to the next joiner
    TEST(world_joiner_left_as_the_only_player_becomes_a_member)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia", 0, false);   // never checked: it sends no hashes
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame && bia->frame > bia->client.takeoverFrame() + 10; }));
        ana->halt();
        ana->client.stop();
        CHECK(readUntil(a, "LEFT WRLD").size() > 0u);
        const uint32_t left = bia->frame;
        bia->sendHashes = true;   // the fight's only player now: its hashes are the room's
        CHECK(waitFor([&] { return bia->frame > left + 30; }));
        auto caio = startJoiner(cfg, c, "Caio");
        CHECK(waitFor([&] { return caio->client.takeoverFrame() != MatchClient::kNoFrame; }));
        CHECK(bia->answered == 1);
    }

    // a world fight one of whose members runs the rollback netcode (its Window) takes joiners like any other: a donor with rollback
    // sends the state of the frame asked once that frame is final (wotm_dropin.hpp DonorAnswer), so the joiner waiting gets its seat
    // and the next one joins
    TEST(world_fight_with_a_rollback_member_takes_joiners)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        ana->client.setBudget(2);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }));
        CHECK(waitFor([&] { return bia->frame > bia->client.takeoverFrame() + 30; }));
        CHECK(bia->client.status() == Status::Running && ana->answered == 1);
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(!ana->failed && !bia->failed);
    }

    // a joiner's Ready is measured against the room's first incomplete frame (the pace the members' inputs run at), not the newest input
    // any member sent: a member with rollback sends inputs past that frame by its window, and a joiner that paces with the room would
    // otherwise be held while the room's newest input is more than kReadyLag ahead of it
    TEST(world_joiner_ready_is_measured_against_the_rooms_first_incomplete_frame)
    {
        ServerConfig cfg = worldConfig();
        cfg.forcedDelay = 8;
        RunningServer rs(cfg);
        std::vector<uint8_t> state(1000, 3);
        auto room = startWorldRoom(cfg, {state, state});
        room->members[0]->client.setBudget(3);
        room->members[0]->ahead = 3;   // runs past its confirmed inputs by its window, as the game does with rollback
        room->members[0]->pace = std::chrono::milliseconds(1);   // faster than the lockstep member, so it does run ahead
        CHECK(waitFor([&] { return room->members[1]->frame > 150u; }));   // the members' lead has settled before the joiner comes
        LineSocket c;
        auto caio = startJoiner(cfg, c, "Caio");
        CHECK(waitFor([&] { return caio->client.takeoverFrame() != MatchClient::kNoFrame; }));
        CHECK(waitFor([&] { return caio->frame > caio->client.takeoverFrame() + 30; }));
        CHECK(!room->members[0]->failed && !room->members[1]->failed && !caio->failed);
    }

    // the frame the state is asked at leaves every donor room to reach it after the ask arrives: a donor with rollback runs past the
    // room's first incomplete frame by its window, and an ask lost on the way comes again a round trip later
    TEST(world_state_is_asked_further_ahead_for_a_rollback_donor_behind_a_long_round_trip)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        ana->client.setBudget(3);
        rs.server.setTestRtt(300);   // 9 frames at the world fight's 30 Hz
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return ana->answered == 1; }));
        const uint32_t seen = ana->askSeenAt.load(), asked = ana->snapshotFrame.load();
        CHECK(seen != MatchClient::kNoFrame && asked >= seen + 5u + 3u + 9u);   // a lone lockstep donor on this machine gets 5 to 6
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }));
        CHECK(!ana->failed && !bia->failed);
    }

    // a joiner still catching up plays no seat: its path doesn't count toward the lead the members are measured against, so a long round
    // trip of its doesn't make the member look behind (held back or taken out as slow). The joiner's delay is cut by the member's
    // rollback window, so its path runs that many frames past its own inputs: counted, it would be the lead, the member that many
    // frames behind it. The server's own measure of that, each window's behind_max, is exact with one member: no machine's load moves it
    TEST(world_joiner_catching_up_moves_no_members_holdback)
    {
        const fs::path dir = tempDir("joinerholdback");
        ServerConfig cfg = worldConfig();
        cfg.diagDir = dir.string();
        cfg.diagEveryMs = 500;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        ana->client.setBudget(3);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient slow;   // gets the state and never says ready
        std::string err;
        CHECK(slow.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(slow, 5000));
        rs.server.setTestRtt(250);
        std::this_thread::sleep_for(std::chrono::seconds(6));
        rs.server.setTestRtt(0);
        CHECK(!ana->failed && ana->client.status() == Status::Running);
        // behind_max is sampleBehind's; hold_behind_max is what the Holdback itself judged her by (holdbackTick, judgeSeats)
        int windows = 0, behind = 0, held = 0;
        std::istringstream diag(readDiagDir(dir));
        for (std::string line; std::getline(diag, line);)
            if (line.find(" player=Ana slot=") != std::string::npos && line.find(" behind_max=") != std::string::npos)
            {
                ++windows;
                behind += line.find(" behind_max=0 ") == std::string::npos;
                held += line.find(" hold_behind_max=0 ") == std::string::npos;
            }
        CHECK(windows >= 6 && behind == 0 && held == 0);
    }

    // a joiner's Window (a hostile one, or its own rollback) changes nothing for the fight's other joiners
    TEST(world_joiners_window_doesnt_close_the_fight_to_joiners)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient hostile;
        std::string err;
        CHECK(hostile.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(hostile, 5000));
        hostile.setBudget(2);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(hostile.status() == Status::Running);
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(!ana->failed);
    }

    // two joiners at once share one state transfer, both take their seats, and both pass their checks
    TEST(world_two_joiners_at_once_both_take_their_seats)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia");
        auto caio = startJoiner(cfg, c, "Caio");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame && caio->client.takeoverFrame() != MatchClient::kNoFrame; }));
        CHECK(bia->client.localPlayer() != caio->client.localPlayer());
        CHECK(waitFor([&] { return bia->frame > bia->client.takeoverFrame() + 60 && caio->frame > caio->client.takeoverFrame() + 60; }));
        CHECK(!ana->failed && !bia->failed && !caio->failed);
        CHECK(bia->client.status() == Status::Running && caio->client.status() == Status::Running);
    }

    // in a world fight of eight humans a player of seats 5 to 8 that leaves hands the seat to a bot: no drop, bot-marked inputs from then
    TEST(world_fight_of_eight_humans_hands_a_left_seat_to_a_bot)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lobby;
        std::vector<std::unique_ptr<WorldMember>> ms;
        for (int i = 0; i < 8; ++i)
        {
            lobby.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*lobby.back(), cfg.port, "P" + std::to_string(i), kWorldPicks[i]) == "JOINED WRLD");
        }
        for (int i = 0; i < 8; ++i)
        {
            Member m;
            m.match = worldMatch(*lobby[static_cast<size_t>(i)]);
            ClientConfig c = clientFor(cfg.port, m);
            c.bots = p::seatList(m.match.at("bots"), 8);
            ms.push_back(std::make_unique<WorldMember>());
            std::string err;
            CHECK(ms.back()->client.start(c, err));
        }
        for (auto &m : ms)
            CHECK(waitStartedRunning(m->client, 5000));
        for (auto &m : ms)
            m->play();
        CHECK(waitFor([&] { return ms[0]->frame > 40; }));
        ms[5]->halt();
        ms[5]->client.stop();
        const uint32_t left = ms[0]->frame;
        CHECK(waitFor([&] { return ms[0]->frame > left + 60; }));
        CHECK(ms[0]->client.dropFrame(5) == 0xFFFFFFFFu);
        CHECK(!ms[0]->inputsOf(left + 60).empty() && ms[0]->inputsOf(left + 60)[5].bot());
        CHECK(!ms[0]->failed);
    }

    // the state goes to a joiner only as fast as its connection takes it, and no send waits on a peer: a browser joiner that reads nothing
    // never holds up the server, so the members' inputs keep flowing while megabytes and its own inputs wait for it (past 15 s, when its
    // inputs alone would have filled what the system buffers). A send that waited on the joiner would hold the member's frames for all
    // of LineSocket::kSendWait (its buffer never empties); a loaded machine's scheduling stalls them for less than half of that
    TEST(world_joiner_that_reads_nothing_never_holds_the_room)
    {
        ServerConfig cfg = worldConfig();
        cfg.wsPort = freePort();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight, {}, 12u << 20);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        const auto mb = worldMatch(b);
        wotm_net::WsLink w;   // connects and joins, then never reads
        std::string err;
        CHECK(w.connect(wsUrl(cfg, "/match"), 2000, err));
        p::Join j;
        j.token = mb.at("token"), j.buildId = "b1", j.configHash = "cfg", j.name = "Bia";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        CHECK(w.sendPacket(packet));
        CHECK(waitFor([&] { return ana->snapshotFrame.load() != MatchClient::kNoFrame; }));
        const size_t from = ana->waits.size();
        std::this_thread::sleep_for(std::chrono::seconds(18));
        ana->halt();
        double longest = 0;
        for (size_t i = from; i < ana->waits.size(); ++i)
            longest = std::max(longest, ana->waits[i]);
        const double sendWaitMs = std::chrono::duration<double, std::milli>(LineSocket::kSendWait).count();
        CHECK(longest < sendWaitMs / 2.0);
        CHECK(!ana->failed);
    }

    // #590: a joiner's round trip while the room's state is on its way to it is our own transfer's, and its delay does not rise for it.
    // The joiner reads nothing, so the 12 MB state stays on its way for the whole test; its round trip reads 5 s (setTestRtt). Without
    // the gate (or with carriesTransfer never true) the advice raises its delay within a few seconds (event=delay player=Bia)
    TEST(world_joiner_delay_does_not_rise_for_the_state_on_its_way)
    {
        const fs::path dir = tempDir("joinerrtt");
        ServerConfig cfg = worldConfig();
        cfg.wsPort = freePort();
        cfg.diagDir = dir.string();
        cfg.diagEveryMs = 500;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight, {}, 12u << 20);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        const auto mb = worldMatch(b);
        wotm_net::WsLink w;   // connects and joins, then never reads
        std::string err;
        CHECK(w.connect(wsUrl(cfg, "/match"), 2000, err));
        p::Join j;
        j.token = mb.at("token"), j.buildId = "b1", j.configHash = "cfg", j.name = "Bia";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        CHECK(w.sendPacket(packet));
        // part of the state has gone out to Bia (her diag line's state_kb): from here her connection carries it. Before that her round
        // trips are clean ones and count
        const auto sentToBia = [&] {
            std::istringstream lines(readDiagDir(dir));
            for (std::string line; std::getline(lines, line);)
                if (line.find(" player=Bia slot=") != std::string::npos && line.find(" state_kb=") != std::string::npos &&
                    line.find(" state_kb=0") == std::string::npos)
                    return true;
            return false;
        };
        CHECK(waitFor(sentToBia, 15000));
        rs.server.setTestRtt(5000, std::stoi(mb.at("you")));   // hers only: her delay also covers the path to Ana
        std::this_thread::sleep_for(std::chrono::seconds(10));
        rs.server.setTestRtt(0);
        ana->halt();
        const std::string diag = readDiagDir(dir);
        CHECK(diag.find(" player=Bia slot=") != std::string::npos);   // its seat was in the match all along
        int raised = 0;   // her delay moved to cover 5 s (15 frames at most; anything from 10 is that, not her path to Ana)
        std::istringstream lines(diag);
        for (std::string line; std::getline(lines, line);)
            if (const size_t at = line.find("event=delay player=Bia "); at != std::string::npos)
                if (const size_t to = line.find(" to=", at); to != std::string::npos && std::atoi(line.c_str() + to + 4) >= 10)
                    ++raised;
        CHECK(raised == 0);
    }

    // #590, the other side: a joiner whose WebSocket answers pings (it reads the state and every ping) gets the whole state, and after it
    // the gate opens again and the delay advice takes its round trip. Its round trip reads 400 ms throughout (setTestRtt): the diag line
    // shows it in rtt_level_ms once the state has gone. Without pongs reaching the gate (or a gate that never opens) it stays at 0
    TEST(world_joiner_round_trip_counts_again_after_the_state)
    {
        const fs::path dir = tempDir("joinerrttback");
        ServerConfig cfg = worldConfig();
        cfg.wsPort = freePort();
        cfg.diagDir = dir.string();
        cfg.diagEveryMs = 500;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        const auto mb = worldMatch(b);
        wotm_net::WsLink w;   // reads everything (the state, the inputs) and answers every ping
        std::string err;
        CHECK(w.connect(wsUrl(cfg, "/match"), 2000, err));
        p::Join j;
        j.token = mb.at("token"), j.buildId = "b1", j.configHash = "cfg", j.name = "Bia";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        CHECK(w.sendPacket(packet));
        std::atomic<bool> stop{false};
        std::thread reader([&] {
            std::vector<uint8_t> in;
            while (!stop && w.pump())
            {
                while (w.nextPacket(in))
                {
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        // her round trip reads 400 ms only once part of the state has gone out to her (her diag line's state_kb): before that her round
        // trips count with no gate at all, so they would show it whatever the gate did after
        const auto sentToBia = [&] {
            std::istringstream lines(readDiagDir(dir));
            for (std::string line; std::getline(lines, line);)
                if (line.find(" player=Bia slot=") != std::string::npos && line.find(" state_kb=") != std::string::npos &&
                    line.find(" state_kb=0") == std::string::npos)
                    return true;
            return false;
        };
        CHECK(waitFor(sentToBia, 15000));
        rs.server.setTestRtt(400, std::stoi(mb.at("you")));
        // the round trip the advice holds for her (diag rtt_level_ms) reaches it once the gate has opened again
        const auto counted = [&] {
            std::istringstream lines(readDiagDir(dir));
            for (std::string line; std::getline(lines, line);)
                if (const size_t at = line.find(" player=Bia slot="); at != std::string::npos)
                    if (const size_t lv = line.find(" rtt_level_ms=", at); lv != std::string::npos && std::atoi(line.c_str() + lv + 14) >= 300)
                        return true;
            return false;
        };
        CHECK(waitFor(counted, 20000));
        stop = true;
        reader.join();
        ana->halt();
    }

    // a joiner that gives up before its takeover (its device can't catch up) closes its match connection: it leaves the world's lobby
    // and its seat is free for the next joiner at once, long before the drop-in time limit
    TEST(world_joiner_that_gives_up_frees_its_seat_at_once)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient slow;
        std::string err;
        CHECK(slow.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(slow, 5000));
        slow.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(worldMatch(c).at("you") == "4");
        CHECK(!ana->failed);
    }

    // a joiner whose match connection is up but whose seat is still the bot's leaves the world's lobby (the page goes away, or the
    // world rotates its stage): its match connection is refused and closed, and the seat is free for the next joiner
    TEST(world_joiner_leaving_the_lobby_before_its_takeover_is_refused_and_frees_the_seat)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient slow;   // connected, never says ready
        std::string err;
        CHECK(slow.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(slow, 5000));
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        CHECK(waitFor([&] { return slow.status() == Status::Rejected; }));
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(worldMatch(c).at("you") == "4");
        CHECK(!ana->failed);
    }

    // with every seated player gone, a joiner still catching up has nobody to catch up with: it is refused and the world resets
    TEST(world_joiner_left_alone_is_refused_and_the_world_resets)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient slow;
        std::string err;
        CHECK(slow.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(slow, 5000));
        std::vector<uint8_t> got;
        uint32_t frame = 0;
        CHECK(waitSnapshot(slow, got, frame));
        ana->halt();
        ana->client.stop();
        CHECK(waitFor([&] { return slow.status() == Status::Rejected; }));
        LineSocket watcher;
        hello(watcher, cfg.port);
        CHECK(waitFor([&] {
            watcher.sendLine("LIST");
            return readUntil(watcher, "LOBBY") == "LOBBY WRLD waiting 0/8 open World - -";
        }));
    }

    // a seat changes hands in a world fight: a joiner that took its seat over and left has its summary written when it leaves, counted
    // from its takeover; one refused before its takeover played nothing and has none, and neither do the bots
    TEST(world_joiner_summaries_follow_who_held_the_seat)
    {
        const fs::path dir = tempDir("joinersummary");
        ServerConfig cfg = worldConfig();
        cfg.diagDir = dir.string();
        cfg.summaryMinSecs = 0;
        cfg.dropInLimitMs = 2000;
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame && bia->frame > bia->client.takeoverFrame() + 10; }));
        bia->halt();
        bia->client.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        MatchClient caio;   // gets the state and never says ready: refused before its takeover
        std::string err;
        CHECK(caio.start(joinerConfig(cfg, worldMatch(c)), err) && waitStartedRunning(caio, 5000));
        CHECK(waitFor([&] { return caio.status() == Status::Rejected; }));
        ana->halt();
        ana->client.stop();
        const std::string all = waitForDiag(dir, "event=match_over");
        CHECK(countOf(all, "event=summary player=Ana slot=0") == 1u);
        CHECK(countOf(all, "event=summary player=Bia slot=4") == 1u);
        CHECK(countOf(all, "event=summary player=Caio") == 0u);
        CHECK(countOf(all, "event=summary player=CPU") == 0u);
    }

    // the fight rotates while one joiner catches up (its match connection up, its seat still the bot's) and another has a seat
    // reserved but no match connection yet: both leave with the members, the one connected refused as the rotation says, and the world
    // waits empty on the next city
    TEST(world_rotation_takes_the_joiners_out_with_the_members)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 2500;
        cfg.worldVoteMs = 500;
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        MatchClient catching;   // connected, never says ready
        std::string err;
        CHECK(catching.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(catching, 5000));
        CHECK(joinWorld(c, cfg.port, "Caio", 10) == "JOINED WRLD");
        CHECK(worldMatch(c).count("join") == 1u);   // reserved, never connects
        CHECK(waitFor([&] { return catching.status() == Status::Rejected; }, 8000));
        CHECK(catching.message().find("world-rotating") != std::string::npos);
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u && readUntil(c, "LEFT WRLD").size() > 0u);
        LineSocket watcher;
        hello(watcher, cfg.port);
        CHECK(waitFor([&] {
            watcher.sendLine("LIST");
            return readUntil(watcher, "LOBBY") == "LOBBY WRLD waiting 0/8 open World - -";
        }));
        LineSocket d;
        CHECK(joinWorld(d, cfg.port, "Duda", 3) == "JOINED WRLD");
        CHECK(worldMatch(d).at("stage") == "4");
    }

    TEST(world_takes_up_to_four_of_a_species_and_stock_monsters_only)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        LineSocket a, b, c, d, e;
        CHECK(joinWorld(a, cfg.port, "Ana", 5) == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        CHECK(joinWorld(c, cfg.port, "Caio", 5) == "JOINED WRLD");
        CHECK(joinWorld(d, cfg.port, "Duda", 5) == "JOINED WRLD");
        CHECK(joinWorld(e, cfg.port, "Edu", 5) == "ERROR that monster is full in the world (4 max), pick another");
        CHECK(joinWorld(e, cfg.port, "Edu", 1) == "JOINED WRLD");
        e.sendLine("MONSTER 5");
        CHECK(readUntil(e, "ERROR") == "ERROR that monster is full in the world (4 max), pick another");
        d.sendLine("MONSTER 5");   // keeping own species when four are in does not count against self
        CHECK(readUntil(d, "MEMBERS WRLD - Ana:5,Bia:5,Caio:5,Duda:5,Edu:1").size() > 0u);
        d.sendLine("MONSTER 2");
        CHECK(readUntil(d, "MEMBERS WRLD - Ana:5,Bia:5,Caio:5,Duda:2,Edu:1").size() > 0u);
        e.sendLine("MONSTER 5");   // one of the four switched away, so the fourth slot is free again
        CHECK(readUntil(e, "MEMBERS WRLD - Ana:5,Bia:5,Caio:5,Duda:2,Edu:5").size() > 0u);
        LineSocket f;
        hello(f, cfg.port);
        f.sendLine("JOIN WRLD Fia 4:somemap");   // a created skin: not in the world
        CHECK(readUntil(f, "").find("stock") != std::string::npos);
        LineSocket g;
        CHECK(joinWorld(g, cfg.port, "Gui", 15).find("playable") != std::string::npos);   // a boss is not a species to pick

        ServerConfig fight = worldConfig();
        fight.worldStartWaitMs = 150;
        RunningServer rf(fight);
        LineSocket p1, p2;
        CHECK(joinWorld(p1, fight.port, "Ana", 5) == "JOINED WRLD");
        CHECK(joinWorld(p2, fight.port, "Bia", 5) == "JOINED WRLD");
        auto m1 = worldMatch(p1);
        auto m2 = worldMatch(p2);
        // the two humans' species, then the six bots' (the lowest stock species nobody holds)
        CHECK(m1["monsters"].rfind("5,5,", 0) == 0u && splitList(m1["monsters"]).size() == 8u);
        CHECK(m2["monsters"] == m1["monsters"]);
    }

    TEST(world_builds_must_agree_and_a_pinned_build_is_enforced)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1") == "JOINED WRLD");   // the first one in sets the build until the world empties
        CHECK(joinWorld(b, cfg.port, "Bia", 1, "b2").rfind("ERROR build differs", 0) == 0u);

        ServerConfig pinned = worldConfig();
        pinned.worldBuild = "live9";
        RunningServer rp(pinned);
        LineSocket c, d;
        CHECK(joinWorld(c, pinned.port, "Caio", 1, "stale").rfind("ERROR build differs", 0) == 0u);
        CHECK(joinWorld(d, pinned.port, "Duda", 1, "live9") == "JOINED WRLD");
    }

    TEST(world_resets_and_takes_new_players_once_everyone_has_left)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1") == "JOINED WRLD");
        auto m = worldMatch(a);
        {
            Member fake;
            fake.match = m;
            MatchClient mc;
            std::string err;
            CHECK(mc.start(clientFor(cfg.port, fake), err));
            CHECK(waitStartedRunning(mc, 5000));
            mc.stop();   // Ana leaves the fight
        }
        CHECK(readUntil(a, "LEFT WRLD").size() > 0u);   // and the world lets go of her seat
        LineSocket watcher;
        hello(watcher, cfg.port);
        watcher.sendLine("LIST");
        CHECK(readUntil(watcher, "LOBBY") == "LOBBY WRLD waiting 0/8 open World - -");
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 1, "b2") == "JOINED WRLD");   // a new build is fine in the emptied world
        CHECK(readUntil(b, "MATCH").size() > 0u);
    }

    TEST(world_does_not_keep_a_ghost_when_a_page_drops)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        {
            LineSocket a;
            hello(a, cfg.port, "b1", "rejoin=1 wire=" + std::to_string(p::kWire));
            a.sendLine("JOIN WRLD Ana 3");
            CHECK(readUntil(a, "JOINED") == "JOINED WRLD");
        }
        LineSocket watcher;
        hello(watcher, cfg.port);
        std::string line;
        for (int i = 0; i < 50 && line != "LOBBY WRLD waiting 0/8 open World - -"; ++i)
        {
            watcher.sendLine("LIST");
            line = readUntil(watcher, "LOBBY");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(line == "LOBBY WRLD waiting 0/8 open World - -");
    }

    // ---- the load generator (wotm_net_load.hpp) against a real server ----

    TEST(load_generator_plays_private_lobbies_in_parallel_and_again_after_the_bots_leave)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        wotm_net::load::Options o;
        o.port = cfg.port;
        o.groups = 2;
        o.bots = 3;
        o.seconds = 1;
        o.rounds = 2;
        const wotm_net::load::Result r = wotm_net::load::run(o);
        CHECK(r.matchesFailed == 0 && r.matchesStarted == 4);
        CHECK(r.failures.empty());
        CHECK(r.frames > 4u * 3u * 20u);   // 4 matches of 3 bots, about 30 frames each at 30 Hz
        CHECK(r.waitMs.size() == r.frames && r.rttMs.size() == 12u);
        CHECK(wotm_net::load::summary(r, o).find("4 match(es) played, 0 failed") == 0u);
        // the rate each match really ran at (frames over the time the loop took), so a slow client side shows in the summary
        CHECK(r.nominalHz > 20 && r.nominalHz < 70 && r.rateHz.size() == 4u);
        CHECK(*std::min_element(r.rateHz.begin(), r.rateHz.end()) > r.nominalHz * 0.5);
        CHECK(wotm_net::load::summary(r, o).find("; frame rate min ") != std::string::npos);
    }

    TEST(load_generator_adds_watchers_that_get_every_frame_and_cost_the_members_nothing)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        wotm_net::load::Options o;
        o.port = cfg.port;
        o.groups = 2;
        o.bots = 3;
        o.watchers = 2;
        o.seconds = 1;
        const wotm_net::load::Result r = wotm_net::load::run(o);
        CHECK(r.matchesFailed == 0 && r.matchesStarted == 2);
        CHECK(r.failures.empty());
        CHECK(r.waitMs.size() == r.frames);   // the members' waits only: a watcher's wait is its own
        CHECK(r.watcherFrames == r.frames / 3u * 2u);   // every watcher got every frame its members played
        CHECK(r.rttMs.size() == 6u);
        CHECK(wotm_net::load::summary(r, o).find("2 match(es) played, 0 failed") == 0u);
        CHECK(wotm_net::load::summary(r, o).find(" + 2 watcher(s)") != std::string::npos);
    }

    // the load bots press varied buttons, never Start or Select: a seat of 1 to 4 pressing Start pauses everyone's fight (a real client
    // turns its own Start into the personal pause and sends none), and Select is not a fighting button
    TEST(load_bots_never_press_start_or_select)
    {
        constexpr uint16_t kStart = 0x0008, kSelect = 0x0001;   // pressed = bit clear (active low)
        uint16_t changed = 0;
        for (uint32_t f = 0; f < 10000; ++f)
        {
            const uint16_t b = wotm_net::load::buttonsOf(f);
            CHECK((b & kStart) != 0 && (b & kSelect) != 0);
            changed |= static_cast<uint16_t>(b ^ wotm_net::load::buttonsOf(f + 1));
        }
        CHECK((changed & 0xFFF6u) == 0xFFF6u);   // every other button still changes
    }

    TEST(load_summary_reports_the_slowest_match_against_the_nominal_rate)
    {
        wotm_net::load::Result r;
        wotm_net::load::Options o;
        r.nominalHz = 30;
        r.rateHz = {29.8, 27.0, 30.0};
        CHECK(wotm_net::load::summary(r, o).find("; frame rate min 27.0 of 30.0 Hz (90.0%) (") != std::string::npos);
        wotm_net::load::Result none;
        CHECK(wotm_net::load::summary(none, o).find("; frame rate n/a (") != std::string::npos);
    }

    // network humans for a world of 16 seats: the load generator says the world's pinned build and fills seats 9 to 16
    TEST(load_generator_plays_a_pinned_world_of_sixteen_seats)
    {
        ServerConfig cfg = sixteenSeatWorld();
        cfg.worldStartWaitMs = 100;
        RunningServer rs(cfg);
        wotm_net::load::Options o;
        o.port = cfg.port;
        o.world = true;
        o.bots = 16;
        o.seconds = 1;
        o.build = "b1";
        o.frameWaitMs = 8000;
        const wotm_net::load::Result r = wotm_net::load::run(o);
        CHECK(r.matchesStarted == 1 && r.matchesFailed == 0);
        CHECK(r.frames >= 16u * 25u);
    }

    // beside real games the load bots send the fight's game configuration, which a harness writes once a game logged it: they wait for it
    TEST(load_generator_takes_its_config_hash_from_a_file_written_after_the_match_formed)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 100;
        RunningServer rs(cfg);
        const Due due = worldMatchDue(cfg);
        cfg.worldStartWaitMs = 1500;
        const std::string config = "0123456789abcdef:fedcba9876543210";
        const std::string path = (std::filesystem::temp_directory_path() / ("wotm_load_config_" + std::to_string(cfg.port))).string();
        std::filesystem::remove(path);
        LineSocket a;   // a real game's member first: its configuration is the fight's
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        wotm_net::load::Options o;
        o.port = cfg.port;
        o.world = true;
        o.bots = 2;
        o.seconds = 2;
        o.build = "b1";
        o.configFile = path;
        wotm_net::load::Result r;
        std::thread bots([&] { r = wotm_net::load::run(o); });
        Member mm;
        mm.match = worldMatch(a, due);
        MatchClient ana;
        std::string err;
        ClientConfig c = clientFor(cfg.port, mm, config);
        c.bots = p::seatList(mm.match.at("bots"), 8);
        CHECK(ana.start(c, err));
        std::ofstream(path) << config << "\n";   // what the harness writes once the game logged its configuration
        CHECK(waitStartedRunning(ana, 10000));
        for (uint32_t f = 0; f < 120; ++f)
        {
            ana.pushSample(PadState{});
            waitFrameRunning(ana, f, 5000);
        }
        bots.join();
        std::filesystem::remove(path);
        CHECK(r.matchesStarted == 1 && r.matchesFailed == 0);
        CHECK(ana.status() == MatchClient::Status::Running);
    }

    TEST(load_generator_fills_the_world_and_rejoins_it_round_after_round)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 100;
        RunningServer rs(cfg);
        wotm_net::load::Options o;
        o.port = cfg.port;
        o.world = true;
        o.bots = 4;
        o.seconds = 1;
        o.rounds = 2;
        const wotm_net::load::Result r = wotm_net::load::run(o);
        CHECK(r.matchesFailed == 0 && r.matchesStarted == 2);
    }

    // a load group that arrives while a world fight is still on (busy, or seated as mid-fight joiners, which a load bot doesn't play)
    // leaves and tries again until the fight is over, then plays a fresh one
    TEST(load_generator_waits_out_a_world_fight_that_is_still_on)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 100;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        std::thread leave([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            ana->halt();
            ana->client.stop();
        });
        wotm_net::load::Options o;
        o.port = cfg.port;
        o.world = true;
        o.bots = 2;
        o.seconds = 1;
        o.build = "b1";   // the fight's
        const wotm_net::load::Result r = wotm_net::load::run(o);
        leave.join();
        CHECK(r.matchesFailed == 0 && r.matchesStarted == 1);
        for (const std::string &f : r.failures)
            std::printf("  %s\n", f.c_str());
    }

    TEST(load_percentile_picks_the_value_at_the_quantile)
    {
        CHECK(wotm_net::load::percentile({}, 0.5) == 0);
        CHECK(wotm_net::load::percentile({5, 1, 3, 2, 4}, 0.5) == 3);
        CHECK(wotm_net::load::percentile({5, 1, 3, 2, 4}, 1.0) == 5);
        CHECK(wotm_net::load::percentile({7}, 0.99) == 7);
    }

    TEST(world_lives_beside_ordinary_lobbies_and_a_leaver_updates_the_seats_at_once)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        LineSocket host;
        hello(host, cfg.port);
        const std::string code = createLobby(host, "Lobby", "Hana", 3);
        CHECK(code.size() == 4u && code != "WRLD");
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 1) == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 2) == "JOINED WRLD");
        CHECK(readUntil(a, "WORLD WRLD waiting seats=2/8").size() > 0u);
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        CHECK(readUntil(a, "WORLD WRLD waiting seats=1/8").size() > 0u);
        a.sendLine("KICK Bia");
        CHECK(readUntil(a, "ERROR").size() > 0u);
        a.sendLine("OWNER Ana");
        CHECK(readUntil(a, "ERROR").size() > 0u);
    }

    TEST(world_seat_count_follows_the_fighters_when_one_leaves_mid_fight)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 1) == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 2) == "JOINED WRLD");
        Member ma, mb;
        ma.match = worldMatch(a);
        mb.match = worldMatch(b);
        MatchClient ca, cb;
        std::string err;
        CHECK(ca.start(clientFor(cfg.port, ma), err) && cb.start(clientFor(cfg.port, mb), err));
        CHECK(waitStartedRunning(ca, 5000) && waitStartedRunning(cb, 5000));
        cb.stop();   // Bia leaves the fight; Ana is still in it
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Caio", 3) == "JOINED WRLD");
        CHECK(readUntil(c, "WORLD WRLD fighting seats=1/8").size() > 0u);
    }

    TEST(world_lines_go_only_to_clients_that_know_wire_two)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a;
        hello(a, cfg.port);   // wire 0
        a.sendLine("JOIN WRLD Ana 3");
        std::string all, line;
        do
        {
            line = readUntil(a, "");
            all += line + "\n";
        } while (!line.empty() && line.rfind("MATCH", 0) != 0u);
        CHECK(all.find("MATCH ") != std::string::npos);
        CHECK(all.find("WORLD ") == std::string::npos);
    }

    // ---- spectators (docs/ONLINE.md "Watching a fight"): WATCH, a member with no seat that gets every input and sends none ----

    // connects at the current wire level and sends WATCH WRLD; returns the first reply line (JOINED or ERROR)
    std::string watchWorld(LineSocket &s, uint16_t port, const std::string &name, const std::string &build = "b1")
    {
        hello(s, port, build, "wire=" + std::to_string(p::kWire));
        s.sendLine("WATCH WRLD " + name);
        return readUntil(s, "");
    }

    // a watcher whose lobby connection `s` is in the world: once its MATCH line comes (watch=1; join=1 for a fight in progress, which
    // sends the room's state first) it runs the fight on its own thread, sending hashes and acks only. `hashSalt`: a watcher whose state
    // went wrong
    std::unique_ptr<WorldMember> playWatcher(const ServerConfig &cfg, LineSocket &s, uint64_t hashSalt = 0)
    {
        const auto match = worldMatch(s, worldMatchDue(cfg));
        CHECK(match.count("watch") && match.at("watch") == "1");
        auto w = std::make_unique<WorldMember>();
        w->joiner = match.count("join") && match.at("join") == "1";
        w->hashSalt = hashSalt;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(match.count("token") && w->client.start(c, err) && waitStartedRunning(w->client, 5000));
        w->play();
        return w;
    }

    // WATCH makes a lobby member with no seat: listed apart (MEMBERS watching=, to level 5 clients only), counted in WORLD and LOBBY
    // (watching=), never in the seats, the countdown, the species or the vote; the fight's MATCH line comes to it with watch=1
    TEST(watch_makes_a_member_with_no_seat_listed_apart_to_clients_that_know_it)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        LineSocket a, w, old;
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");   // a watcher alone starts no countdown
        CHECK(readUntil(w, "MEMBERS") == "MEMBERS WRLD - - watching=Wes");
        CHECK(readUntil(w, "WORLD").find("waiting seats=0/8") != std::string::npos);
        const Due due = worldMatchDue(cfg);
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "MEMBERS") == "MEMBERS WRLD - Ana:3 watching=Wes");
        CHECK(readUntil(w, "MEMBERS WRLD - Ana:3 watching=Wes").size() > 0u);
        CHECK(readUntil(a, "WORLD WRLD waiting seats=1/8").find("watching=1") != std::string::npos);
        hello(old, cfg.port, "b1", "wire=4");
        old.sendLine("LIST");
        CHECK(readUntil(old, "LOBBY WRLD") == "LOBBY WRLD waiting 1/8 open World - Ana");   // an older page never sees a watcher
        w.sendLine("LIST");
        CHECK(readUntil(w, "LOBBY WRLD") == "LOBBY WRLD waiting 1/8 open World - Ana watching=1");
        w.sendLine("MONSTER 2");
        CHECK(readUntil(w, "ERROR").find("watcher") != std::string::npos);
        w.sendLine("VOTE 4");
        CHECK(readUntil(w, "ERROR").size() > 0u);
        const auto ma = worldMatch(a, due), mw = worldMatch(w, due);
        CHECK(ma.count("watch") == 0u && ma.at("you") == "0");
        CHECK(mw.count("watch") && mw.at("watch") == "1" && mw.count("join") == 0u && mw.at("you") == "0" && mw.at("players") == "8");
        CHECK(mw.at("token") != ma.at("token") && mw.at("seed") == ma.at("seed") && mw.at("bots") == "1,2,3,4,5,6,7");
        CHECK(splitList(mw.at("names"))[1] == "CPU2");   // the watcher took no seat
    }

    // a watcher in the world before the fight starts is in from its first frame: Welcome with no seat, Start with the members, every
    // seat's inputs as the members get them; whatever it pushes reaches nobody and it is never seated
    TEST(watcher_of_a_waiting_world_is_in_from_the_first_frame_and_sends_no_input)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        std::map<std::string, std::string> fight;
        auto ana = playWorldMember(cfg, a, fight);
        auto wes = playWatcher(cfg, w);
        CHECK(!wes->joiner && wes->client.watching() && wes->client.localPlayer() == -1 && wes->client.players() == 8);
        CHECK(wes->client.pushSample(pressed(0x1)) == MatchClient::kNoFrame);
        wes->client.pushLocal(20, pressed(0x4000));
        wes->client.ready(10);
        CHECK(waitFor([&] { return ana->frame > 80 && wes->frame > 80; }));
        bool same = true, seats = true;
        for (uint32_t f = 0; f < 80; ++f)
        {
            const std::vector<PadState> x = ana->inputsOf(f), y = wes->inputsOf(f);
            same = same && x.size() == 8u && x == y;
            if (x.size() == 8u)
                seats = seats && !x[0].bot() && x[1].bot() && x[7].bot() && x[0].buttons != pressed(0x4000).buttons;
        }
        CHECK(same && seats);
        CHECK(wes->client.takeoverFrame() == MatchClient::kNoFrame && wes->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !wes->failed);
    }

    // a watcher of a fight in progress gets the room's state as a joiner does (a member's, relayed), then the inputs from its frame,
    // and runs the same frames as the member; the room never waits for it, no seat changes hands, its hashes match and it stays
    TEST(watcher_mid_fight_gets_the_rooms_state_and_the_inputs_since_and_takes_no_seat)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const uint32_t joinedAt = ana->frame;
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        auto wes = playWatcher(cfg, w);
        CHECK(wes->joiner && wes->client.watching());
        CHECK(waitFor([&] { return wes->snapshotFrame.load() != MatchClient::kNoFrame; }));
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(wes->client.snapshot(got, from) && got == ana->state && from == ana->snapshotFrame.load() && from >= joinedAt);
        CHECK(waitFor([&] { return wes->frame > from + 60 && ana->frame > from + 60; }, 10000));
        bool same = true, bots = true;
        for (uint32_t f = from; f < from + 60; ++f)
        {
            const std::vector<PadState> x = ana->inputsOf(f), y = wes->inputsOf(f);
            same = same && x.size() == 8u && x == y;
            for (size_t k = 4; k < x.size(); ++k)
                bots = bots && x[k].bot();
        }
        CHECK(same && bots);
        CHECK(wes->client.takeoverFrame() == MatchClient::kNoFrame);
        CHECK(longestWait(*ana, joinedAt, from + 60) < 100.0);   // nobody waited on the watcher
        CHECK(wes->client.status() == MatchClient::Status::Running && !ana->failed && !wes->failed);
        CHECK(wes->client.newestFrame() >= wes->frame.load());
    }

    // a watcher whose state hashes differ from the room's is told (Desync) and dropped, alone: the room plays on, no desync for it
    TEST(watcher_whose_state_differs_is_told_and_dropped_while_the_room_plays_on)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        auto wes = playWatcher(cfg, w, 7u);
        CHECK(waitFor([&] { return wes->client.status() == MatchClient::Status::Desynced; }, 10000));
        CHECK(wes->client.message().find("differs") != std::string::npos);
        CHECK(readUntil(w, "LEFT WRLD").size() > 0u);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // the cap (--spectators), the owner's SET watch=0, a fight that can't send its state (no drop-in: a private lobby's), and a watcher
    // that can't be made owner
    TEST(watch_is_refused_past_the_cap_when_turned_off_and_mid_fight_without_drop_in)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        cfg.spectators = 1;
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(watchWorld(w1, cfg.port, "Wes") == "JOINED WRLD");
        CHECK(watchWorld(w2, cfg.port, "Vic").rfind("ERROR watch-full", 0) == 0u);
        w2.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w2, "").rfind("ERROR name already taken", 0) == 0u);
        // a watcher whose lobby connection closed still watches the match: its name stays taken and it still counts against the cap
        {
            ServerConfig one = worldConfig();
            one.spectators = 1;
            RunningServer rs1(one);
            LineSocket a1, x, y;
            std::map<std::string, std::string> fight;
            auto ana = startWorldFight(one, a1, fight);
            CHECK(watchWorld(x, one.port, "Wes") == "JOINED WRLD");
            auto wes = playWatcher(one, x);
            CHECK(waitFor([&] { return wes->frame > 10; }, 10000));
            x.close();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(watchWorld(y, one.port, "Wes").rfind("ERROR name already taken", 0) == 0u);
            y.sendLine("WATCH WRLD Vic");
            CHECK(readUntil(y, "").rfind("ERROR watch-full", 0) == 0u);
            CHECK(wes->client.status() == MatchClient::Status::Running && !ana->failed);
        }
        LineSocket host, guest, w3;
        hello(host, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        const std::string code = createLobby(host, "Lobby", "Hana", 3);
        host.sendLine("SET watch=0");
        CHECK(readUntil(host, "SETTINGS").size() > 0u);
        hello(w3, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w3.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(w3, "").rfind("ERROR watch-off", 0) == 0u);
        host.sendLine("SET watch=1");
        CHECK(readUntil(host, "SETTINGS").size() > 0u);
        w3.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(w3, "") == "JOINED " + code);
        host.sendLine("OWNER Wes");
        CHECK(readUntil(host, "ERROR").find("watches") != std::string::npos);
        // a private match in progress has no state to send: a watcher is refused until the next one starts
        hello(guest, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        guest.sendLine("JOIN " + code + " Gil 1");
        CHECK(readUntil(guest, "JOINED") == "JOINED " + code);
        host.sendLine("START");
        Member mh, mg;
        mh.match = worldMatch(host);
        mg.match = worldMatch(guest);
        CHECK(mh.match.count("watch") == 0u && mg.match.count("watch") == 0u);
        const auto mw = worldMatch(w3);   // the watcher in the lobby gets the match from its start
        CHECK(mw.count("watch") && mw.at("watch") == "1" && mw.count("join") == 0u);
        MatchClient ch, cg;
        std::string err;
        CHECK(ch.start(clientFor(cfg.port, mh), err) && cg.start(clientFor(cfg.port, mg), err));
        CHECK(waitStartedRunning(ch, 5000) && waitStartedRunning(cg, 5000));
        LineSocket w4;
        hello(w4, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w4.sendLine("WATCH " + code + " Vic");
        const std::string got4 = readUntil(w4, "");
        CHECK(got4.rfind("ERROR watch-unsupported", 0) == 0u);
    }

    // a watcher's acks bound the input history: one that never reaches the fight (acks nothing) is dropped once the fight is
    // watchBehindMs ahead of it; one that came mid-fight and never connects is dropped after joinTimeoutMs
    TEST(watcher_that_falls_behind_or_never_arrives_is_dropped)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600;
        cfg.watchBehindMs = 500;
        cfg.joinTimeoutMs = 700;
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(watchWorld(w1, cfg.port, "Wes") == "JOINED WRLD");
        std::map<std::string, std::string> fight;
        auto ana = playWorldMember(cfg, a, fight);
        CHECK(readUntil(w1, "MATCH").size() > 0u);   // its game never comes: 15 frames later the fight no longer waits for its acks
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(readUntil(w1, "LEFT WRLD", 5000).size() > 0u);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(450));   // the lag rule, long before joinTimeoutMs
        CHECK(watchWorld(w2, cfg.port, "Vic") == "JOINED WRLD");
        CHECK(readUntil(w2, "MATCH").find("join=1") != std::string::npos);
        CHECK(readUntil(w2, "LEFT WRLD", 5000).size() > 0u);
        CHECK(!ana->failed && ana->client.status() == MatchClient::Status::Running);
    }

    // a seat that leaves mid-fight (neutral from its drop frame) reaches the watchers too: they run on past it with the room, and the
    // seat's frozen acks never count against them, so none is dropped as fallen behind; with `spectateDelayMs` the watchers run that
    // late, and the seat's last inputs still reach them
    void watcherRunsOnPastASeatThatLeaves(int spectateDelayMs)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600;
        cfg.watchBehindMs = 1000;
        cfg.spectateDelayMs = spectateDelayMs;
        RunningServer rs(cfg);
        LineSocket a, b, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 2) == "JOINED WRLD");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        // every client starts before any waits for the fight's start (it starts once all of them are in)
        std::vector<std::unique_ptr<WorldMember>> all;
        for (LineSocket *s : {&a, &b, &w})
        {
            const auto match = worldMatch(*s);
            all.push_back(std::make_unique<WorldMember>());
            ClientConfig c = joinerConfig(cfg, match);
            c.watch = match.count("watch") != 0u;
            std::string err;
            CHECK(all.back()->client.start(c, err));
        }
        for (auto &m : all)
        {
            CHECK(waitStartedRunning(m->client, 5000));
            m->play();
        }
        WorldMember *ana = all[0].get(), *bia = all[1].get(), *wes = all[2].get();
        CHECK(waitFor([&] { return ana->frame > 40 && wes->frame > 40; }));
        bia->halt();
        bia->client.stop();   // Bia closes her tab: her seat (2 of 8, not a bot's) is neutral from here
        const uint32_t left = ana->frame;
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));   // twice the lag limit
        CHECK(ana->frame > left + 40);
        CHECK(wes->frame > left + 40 && wes->frame + 30 > ana->frame);
        CHECK(wes->client.status() == MatchClient::Status::Running && !wes->failed && !ana->failed);
    }

    TEST(watcher_runs_on_past_a_seat_that_leaves_mid_fight) { watcherRunsOnPastASeatThatLeaves(0); }

    // the delay holds the seat that left back from the room's frontier, not its own frozen one (12 frames at 30 Hz here)
    TEST(watcher_runs_on_past_a_seat_that_leaves_with_a_spectate_delay) { watcherRunsOnPastASeatThatLeaves(400); }

    // a fight takes as many watchers as --spectators allows: the 33rd's acks and hashes are heard as its own (a peer's tag once had room
    // for 32 watchers per lobby; the 33rd's read as the next lobby's first seat, so it never acked and was dropped as fallen behind), and
    // the server's UDP host has a peer for every one of them (one lobby here: 8 seats and 16 more peers were all it once had)
    TEST(watcher_past_the_32nd_is_heard_as_itself)
    {
        ServerConfig cfg = worldConfig();
        cfg.lobbies = 1;
        cfg.worldStartWaitMs = 1500;
        cfg.watchBehindMs = 3000;   // short, so a watcher whose acks go unheard is dropped within the test; long enough for 33 to attach
        cfg.spectators = 40;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        for (int i = 0; i < 33; ++i)
        {
            lines.push_back(std::make_unique<LineSocket>());
            CHECK(watchWorld(*lines.back(), cfg.port, "W" + std::to_string(i)) == "JOINED WRLD");
        }
        LineSocket a;
        std::map<std::string, std::string> fight;
        const Due due = worldMatchDue(cfg);
        auto ana = startWorldFight(cfg, a, fight);
        // every watcher's client starts before any waits for the fight (33 at once: one by one would leave the last too far behind)
        std::vector<std::unique_ptr<WorldMember>> watchers;
        for (auto &l : lines)
        {
            const auto match = worldMatch(*l, due);
            watchers.push_back(std::make_unique<WorldMember>());
            ClientConfig c = joinerConfig(cfg, match);
            c.watch = true;
            std::string err;
            CHECK(match.count("watch") && watchers.back()->client.start(c, err));
        }
        for (auto &w : watchers)
        {
            CHECK(waitStartedRunning(w->client, 10000));
            w->play();
        }
        CHECK(waitFor([&] { return std::all_of(watchers.begin(), watchers.end(), [](const auto &w) { return w->frame > 60; }); }, 15000));
        std::this_thread::sleep_for(std::chrono::milliseconds(6000));   // twice the lag limit
        for (const auto &w : watchers)
            CHECK(w->client.status() == MatchClient::Status::Running && !w->failed);
        CHECK(!ana->failed);
    }

    // a watcher and a fighter never share a name, even once a native one's lobby connection has gone (it is still in the match): JOIN
    // is refused a name a watcher in the match holds and WATCH a name a seat holds, so a watcher leaving can never take a fighter out
    TEST(watcher_and_fighter_names_never_collide)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, w, j, v;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(watchWorld(w, cfg.port, "Bob") == "JOINED WRLD");
        std::map<std::string, std::string> fight;
        auto ana = playWorldMember(cfg, a, fight);
        auto bob = playWatcher(cfg, w);
        a.close();   // both native: their lobby connections close once the fight runs
        w.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        hello(j, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        j.sendLine("JOIN WRLD Bob 2");
        CHECK(readUntil(j, "") == "ERROR name already taken in the lobby");
        CHECK(watchWorld(v, cfg.port, "Ana") == "ERROR name already taken in the lobby");
        CHECK(waitFor([&] { return ana->frame > 60; }));
        CHECK(!ana->failed && !bob->failed && ana->client.status() == MatchClient::Status::Running);
    }

    // a kept state is handed out only while a watcher that gets it is not already too far behind to stay: past half the lag limit the
    // next watcher gets a fresh state, and stays
    TEST(kept_state_older_than_half_the_lag_limit_is_not_handed_out)
    {
        ServerConfig cfg = worldConfig();
        cfg.watchBehindMs = 1200;   // the cache keeps its default life (60 s): the lag limit bounds it
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(watchWorld(w1, cfg.port, "Wes") == "JOINED WRLD");
        auto wes = playWatcher(cfg, w1);
        CHECK(waitFor([&] { return wes->snapshotFrame.load() != MatchClient::kNoFrame; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(900));
        CHECK(watchWorld(w2, cfg.port, "Vic") == "JOINED WRLD");
        auto vic = playWatcher(cfg, w2);
        CHECK(waitFor([&] { return vic->snapshotFrame.load() != MatchClient::kNoFrame; }));
        CHECK(vic->snapshotFrame.load() > wes->snapshotFrame.load() && ana->answered == 2);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(vic->client.status() == MatchClient::Status::Running && !vic->failed && !ana->failed);
    }

    // a watcher that leaves while the state is on its way does not waste the donor's upload: the transfer runs on and the next watcher
    // gets it, with no second ask
    TEST(state_on_its_way_outlives_a_watcher_that_leaves)
    {
        ServerConfig cfg = worldConfig();
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight, std::chrono::milliseconds(500));
        CHECK(watchWorld(w1, cfg.port, "Wes") == "JOINED WRLD");
        {
            auto wes = playWatcher(cfg, w1);
            CHECK(waitFor([&] { return ana->answered == 1; }));
            wes->halt();
            wes->client.stop();
        }
        w1.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(800));   // the state arrives with nobody waiting for it
        CHECK(watchWorld(w2, cfg.port, "Vic") == "JOINED WRLD");
        auto vic = playWatcher(cfg, w2);
        CHECK(waitFor([&] { return vic->snapshotFrame.load() != MatchClient::kNoFrame; }));
        CHECK(ana->answered == 1);
        CHECK(!vic->failed && !ana->failed);
    }

    // the rotation takes the watchers out with the members, with the same refusal (their pages come back as watchers)
    TEST(world_rotation_closes_the_watchers_too)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldRotateMs = 1500;
        cfg.worldVoteMs = 0;
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        auto wes = playWatcher(cfg, w);
        CHECK(waitFor([&] { return wes->client.status() == MatchClient::Status::Rejected; }, 5000));
        CHECK(wes->client.message().find("world-rotating next=") != std::string::npos);
        CHECK(readUntil(w, "LEFT WRLD").size() > 0u);
    }

    // the server keeps the last agreed state: a second watcher inside the cache's life gets it (and the inputs since its frame) with no
    // new ask to the donors; after it expires the next watcher gets a fresh one
    TEST(watchers_share_the_kept_state_until_it_expires)
    {
        ServerConfig cfg = worldConfig();
        cfg.stateCacheMs = 1200;
        RunningServer rs(cfg);
        LineSocket a, w1, w2, w3;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(watchWorld(w1, cfg.port, "Wes") == "JOINED WRLD");
        auto wes = playWatcher(cfg, w1);
        CHECK(waitFor([&] { return wes->snapshotFrame.load() != MatchClient::kNoFrame; }));
        CHECK(ana->answered == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(watchWorld(w2, cfg.port, "Vic") == "JOINED WRLD");
        auto vic = playWatcher(cfg, w2);
        CHECK(waitFor([&] { return vic->snapshotFrame.load() != MatchClient::kNoFrame; }));
        CHECK(vic->snapshotFrame.load() == wes->snapshotFrame.load() && ana->answered == 1);
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(vic->client.snapshot(got, from) && got == ana->state);
        CHECK(waitFor([&] { return vic->frame > from + 40 && wes->frame > from + 40; }, 10000));
        CHECK(vic->inputsOf(from + 20) == ana->inputsOf(from + 20) && !vic->inputsOf(from + 20).empty());
        std::this_thread::sleep_for(std::chrono::milliseconds(1400));
        CHECK(watchWorld(w3, cfg.port, "Zoe") == "JOINED WRLD");
        auto zoe = playWatcher(cfg, w3);
        CHECK(waitFor([&] { return zoe->snapshotFrame.load() != MatchClient::kNoFrame; }));
        CHECK(zoe->snapshotFrame.load() > wes->snapshotFrame.load() && ana->answered == 2);
        CHECK(!ana->failed && !wes->failed && !vic->failed);
    }

    // --spectate-delay: a watcher's inputs are relayed only once they are that old, so it sees the fight late and nothing else changes;
    // a watcher mid-fight would get the live state, so it is refused until a kept state is old enough
    TEST(spectate_delay_relays_a_watchers_inputs_late)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600;
        cfg.spectateDelayMs = 1000;   // 30 frames at the 8-seat fight's 30 Hz
        RunningServer rs(cfg);
        LineSocket a, w, late;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        std::map<std::string, std::string> fight;
        auto ana = playWorldMember(cfg, a, fight);
        auto wes = playWatcher(cfg, w);
        CHECK(waitFor([&] { return ana->frame > 150; }));
        const uint32_t behind = wes->client.newestFrame(), live = ana->client.newestFrame();
        CHECK(live > behind + 20 && live < behind + 45);
        CHECK(waitFor([&] { return wes->frame > 60; }));
        CHECK(wes->inputsOf(40) == ana->inputsOf(40) && !wes->inputsOf(40).empty());
        CHECK(!ana->failed && !wes->failed);
        CHECK(watchWorld(late, cfg.port, "Vic").rfind("ERROR watch-unsupported", 0) == 0u);
    }

    // the owner's removal holds for watching too, and a watcher whose page drops leaves no ghost (a ghost comes back as a player)
    TEST(watcher_is_banned_like_a_player_and_leaves_no_ghost)
    {
        ServerConfig cfg = testConfig();
        RunningServer rs(cfg);
        LineSocket host, w, again;
        hello(host, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        const std::string code = createLobby(host, "Lobby", "Hana", 3);
        hello(w, cfg.port, "b1", "rejoin=1 wire=" + std::to_string(p::kWire));
        w.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(w, "") == "JOINED " + code);
        CHECK(readUntil(host, "MEMBERS " + code + " Hana Hana:3 watching=Wes").size() > 0u);
        w.close();   // its page went away: no place is kept, the lobby lists no watcher
        CHECK(readUntil(host, "MEMBERS " + code + " Hana Hana:3", 3000) == "MEMBERS " + code + " Hana Hana:3");
        hello(again, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        again.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(again, "") == "JOINED " + code);
        host.sendLine("KICK Wes");
        CHECK(readUntil(again, "KICKED").size() > 0u);
        again.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(again, "").rfind("ERROR you were removed", 0) == 0u);
    }

    // a watcher's token on a client that did not ask to watch, and a seat's token on one that did: both refused (Welcome's kWatcherSlot
    // is taken only where it is expected)
    TEST(welcome_without_a_seat_is_taken_only_by_a_client_that_watches)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        LineSocket host, guest, w;
        hello(host, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        const std::string code = createLobby(host, "Lobby", "Hana", 3);
        hello(guest, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        guest.sendLine("JOIN " + code + " Gil 1");
        CHECK(readUntil(guest, "JOINED") == "JOINED " + code);
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w.sendLine("WATCH " + code + " Wes");
        CHECK(readUntil(w, "") == "JOINED " + code);
        host.sendLine("START");
        Member mh, mg, mw;
        mh.match = worldMatch(host);
        mg.match = worldMatch(guest);
        mw.match = worldMatch(w);
        ClientConfig player = clientFor(cfg.port, mw);   // the watcher's token, on a client that expects a seat
        ClientConfig watcher = clientFor(cfg.port, mg);   // Gil's seat, on a client that expects none
        watcher.watch = true;
        MatchClient cp, cw;
        std::string err;
        CHECK(cp.start(player, err) && cw.start(watcher, err));
        CHECK(waitFor([&] { return cp.status() == MatchClient::Status::Rejected && cw.status() == MatchClient::Status::Rejected; }));
        CHECK(cp.message().find("no seat") != std::string::npos && cw.message().find("a seat") != std::string::npos);
    }

    // ---- The server's own copy of a world fight (docs/investigacoes/2026-12-05/server-sim) ----

    // what the server gave its copy of each fight it started (ServerConfig::simStart stands in for the process), in order
    struct CopyStarts
    {
        std::mutex mu;
        std::vector<std::map<std::string, std::string>> envs;
        std::atomic<bool> startable{true};   // false: the copy could not start
        // the environment of the n-th copy (1 = the first), once the server started it; empty if it never does within `ms`
        std::map<std::string, std::string> wait(size_t n = 1, int ms = 5000)
        {
            std::map<std::string, std::string> out;
            waitFor([&] {
                std::lock_guard<std::mutex> lk(mu);
                if (envs.size() >= n)
                    out = envs[n - 1];
                return envs.size() >= n;
            }, ms);
            return out;
        }
        size_t count()
        {
            std::lock_guard<std::mutex> lk(mu);
            return envs.size();
        }
    };

    ServerConfig copyConfig(CopyStarts &starts)
    {
        ServerConfig c = worldConfig();
        c.simStart = [&starts](const std::vector<std::string> &env) {
            std::map<std::string, std::string> kv;
            for (const std::string &e : env)
                kv[e.substr(0, e.find('='))] = e.substr(e.find('=') + 1);
            std::lock_guard<std::mutex> lk(starts.mu);
            starts.envs.push_back(kv);
            return starts.startable.load();
        };
        return c;
    }

    // the server's copy as the test plays it: a spectator from the fight's first frame, with the address, token and bot seats the server
    // gave it; it answers the server's asks with its own state (bytes apart from the members') and hashes like a member
    std::unique_ptr<WorldMember> playCopy(const std::map<std::string, std::string> &env, uint64_t hashSalt = 0, const std::string &config = "cfg",
                                          std::chrono::milliseconds pace = std::chrono::milliseconds(5), int wire = p::kWire,
                                          const std::function<void(WorldMember &)> &before = {})   // sets it up before it plays
    {
        auto c = std::make_unique<WorldMember>();
        c->pace = pace;
        if (before)
            before(*c);
        ClientConfig cc;
        CHECK(env.count("WOTM_NET") && env.count("WOTM_NETTOKEN"));
        if (!env.count("WOTM_NET"))
            return c;
        wotm_net::splitServerAddress(env.at("WOTM_NET"), cc.host, cc.port);
        cc.token = env.at("WOTM_NETTOKEN");
        cc.buildId = "b1";
        cc.configHash = config;
        cc.name = env.count("WOTM_NETNAME") ? env.at("WOTM_NETNAME") : "x";
        cc.bots = p::seatList(env.count("WOTM_NETBOTS") ? env.at("WOTM_NETBOTS") : "",
                              env.count("WOTM_PLAYERS") ? std::atoi(env.at("WOTM_PLAYERS").c_str()) : 8);   // (a fight past 8 seats says them)
        cc.watch = true;
        cc.wire = wire;
        cc.lateJoin = c->joiner = env.count("WOTM_NETJOIN") && env.at("WOTM_NETJOIN") == "1";   // a copy started mid-fight
        c->hashSalt = hashSalt;
        c->state.assign(50000, 0x5A);
        std::string err;
        CHECK(c->client.start(cc, err));
        const bool started = waitStartedRunning(c->client, 5000, config == "cfg");
        CHECK(started || config != "cfg");   // another configuration may be refused before the fight starts
        if (started)
            c->play();
        return c;
    }

    // a world fight's match starts the server's copy: the environment a member's MATCH line gives its game, as a spectator the server
    // trusts (WOTM_NETWATCH, WOTM_NETSIM), headless and silent, with a token of its own. It runs every seat's inputs from the first frame
    // and is listed nowhere: no watching= count, no place in the spectators' cap
    TEST(world_fight_starts_the_servers_copy_with_the_fights_environment_unlisted)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.spectators = 1;
        cfg.simEnv = {"WOTM_AIVSAI=1"};   // --sim-env: what a check gives every member's game too
        RunningServer rs(cfg);
        LineSocket a, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        std::map<std::string, std::string> fight;
        auto ana = playWorldMember(cfg, a, fight);
        const auto env = starts.wait();
        CHECK(env.size() > 0u && starts.count() == 1u);
        if (env.empty())
            return;
        CHECK(env.at("WOTM_NET") == "127.0.0.1:" + std::to_string(cfg.port));
        CHECK(env.at("WOTM_MATCH") == fight.at("monsters") + "," + fight.at("stage"));
        CHECK(env.at("WOTM_PLAYERS") == fight.at("players") && env.at("WOTM_FIXEDSTEP") == fight.at("step") && env.at("WOTM_SEED") == fight.at("seed"));
        CHECK(env.at("WOTM_KILLTARGET") == fight.at("wins") && env.at("WOTM_MODIFIERS") == fight.at("mods") && env.at("WOTM_NETBOTS") == fight.at("bots"));
        CHECK(env.at("WOTM_NETWATCH") == "1" && env.at("WOTM_NETSIM") == "1" && env.at("WOTM_HEADLESS") == "1" && env.at("WOTM_MUTE") == "1");
        CHECK(env.at("WOTM_SETTINGS") == "0" && env.count("WOTM_LOCALPLAYER") && env.count("WOTM_NETJOIN") == 0u);
        CHECK(env.count("WOTM_VBLANK_SPIN") && env.at("WOTM_VBLANK_SPIN") == "0");   // its clock thread sleeps: nothing to present on time
        CHECK(env.at("WOTM_AIVSAI") == "1" && env.count("HOME") == 0u);
        CHECK(!env.at("WOTM_NETTOKEN").empty() && env.at("WOTM_NETTOKEN") != fight.at("token"));
        auto copy = playCopy(env);
        CHECK(copy->client.watching() && copy->client.localPlayer() == -1);
        CHECK(waitFor([&] { return ana->frame > 60 && copy->frame > 60; }));
        bool same = true;
        for (uint32_t f = 0; f < 60; ++f)
            same = same && ana->inputsOf(f).size() == 8u && ana->inputsOf(f) == copy->inputsOf(f);
        CHECK(same);
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");   // the one spectator's place is free: the copy takes none
        a.sendLine("LIST");
        CHECK(readUntil(a, "LOBBY WRLD").find("watching=1") != std::string::npos);
        CHECK(!ana->failed && !copy->failed && copy->client.status() == MatchClient::Status::Running);
    }

    // a joiner's state comes from the server's copy alone (one copy is enough: it is the server's own computation); no member uploads
    // one while the copy runs
    TEST(servers_copy_is_the_only_donor_while_it_runs)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->snapshotFrame.load() != MatchClient::kNoFrame; }, 10000));
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(bia->client.snapshot(got, from) && got == copy->state && from == copy->snapshotFrame.load());
        CHECK(copy->answered == 1 && ana->answered == 0);
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // two members whose states differ end a match for everyone under the quorum; with the server's copy holding one of the two states,
    // the other member is taken out and the fight goes on
    TEST(servers_copy_settles_a_disagreement_between_two_members)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 2) == "JOINED WRLD");
        std::vector<std::unique_ptr<WorldMember>> ms;   // both games join before either starts (the fight waits for every seat)
        for (LineSocket *s : {&a, &b})
        {
            Member mm;
            mm.match = worldMatch(*s);
            ClientConfig c = clientFor(cfg.port, mm);
            c.bots = p::seatList(mm.match.count("bots") ? mm.match.at("bots") : "", 8);
            ms.push_back(std::make_unique<WorldMember>());
            std::string err;
            CHECK(ms.back()->client.start(c, err));
        }
        ms[1]->hashSalt = 5u;   // Bia's state goes wrong
        for (auto &w : ms)
        {
            CHECK(waitStartedRunning(w->client, 5000));
            w->play();
        }
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return bia->client.status() == MatchClient::Status::Desynced; }, 10000));
        CHECK(bia->client.message().find("taken out") != std::string::npos);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 40 && copy->frame > at + 40; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && copy->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !copy->failed);
    }

    // a copy whose state no member holds is the one out (its own bug, or a platform's bits): it is told, the fight goes on under the
    // members' quorum, the diagnostics say so, and a joiner's state comes from the members again
    TEST(servers_copy_no_member_agrees_with_is_the_one_out)
    {
        const fs::path dir = tempDir("copyout");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait(), 9u);
        CHECK(waitFor([&] { return copy->client.status() == MatchClient::Status::Desynced; }, 10000));
        CHECK(waitForDiag(dir, "event=sim_desync").find("event=sim_desync frame=") != std::string::npos);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->snapshotFrame.load() != MatchClient::kNoFrame; }, 10000));
        CHECK(ana->answered == 1 && copy->answered == 0);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed && !bia->failed);
    }

    // the copy's kills and deaths (Score) are the ones the server keeps: a diagnostics line on each change and each player's in the
    // match summary; a member's Score is never heard
    TEST(servers_copy_score_reaches_the_summary_and_a_members_is_not_heard)
    {
        const fs::path dir = tempDir("copyscore");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 30; }));
        ana->client.sendScore(20, {9, 9, 9, 9, 9, 9, 9, 9}, {9, 9, 9, 9, 9, 9, 9, 9});
        copy->client.sendScore(25, {2, 0, 0, 0, 1, 0, 0, 0}, {0, 1, 0, 0, 0, 0, 2, 0});
        const std::string all = waitForDiag(dir, "event=score");
        CHECK(all.find("event=score frame=25 kills=2,0,0,0,1,0,0,0 deaths=0,1,0,0,0,0,2,0") != std::string::npos);
        CHECK(all.find("kills=9") == std::string::npos);
        ana->halt();
        ana->client.stop();
        CHECK(waitForDiag(dir, "event=summary player=Ana").find(" kills=2 deaths=0") != std::string::npos);
    }

    // a copy that joins with another game configuration is refused once the fight's is known, whichever of the two arrived first
    TEST(servers_copy_with_another_configuration_is_refused)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait(), 0u, "other");
        CHECK(waitFor([&] { return copy->client.status() == MatchClient::Status::Rejected; }));
        CHECK(copy->client.message().find("configuration differs") != std::string::npos);
        CHECK(ana->client.status() == MatchClient::Status::Running);
    }

    // the copy ends with its fight: the rotation refuses it like everyone else, and the next fight starts a new one; one that could not
    // start leaves the fight as it is today
    TEST(servers_copy_ends_with_its_fight_and_the_next_fight_starts_another)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.worldRotateMs = 1500;
        cfg.worldVoteMs = 0;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->client.status() == MatchClient::Status::Rejected; }, 5000));
        CHECK(copy->client.message().find("world-rotating") != std::string::npos);
        starts.startable = false;
        auto bia = startWorldFight(cfg, b, fight);
        CHECK(starts.wait(2).size() > 0u);
        const uint32_t at = bia->frame;
        CHECK(waitFor([&] { return bia->frame > at + 30; }));
        CHECK(bia->client.status() == MatchClient::Status::Running && !bia->failed);
    }

    // the spectators' delay (--spectate-delay) is for people watching: the server's copy gets every input as it arrives, so it runs with
    // the room, and a joiner's state from it is a live one the joiner takes its seat from
    TEST(servers_copy_runs_with_the_room_whatever_the_spectators_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.spectateDelayMs = 3000;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        const uint32_t late = static_cast<uint32_t>(cfg.spectateDelayMs / p::frameMs(std::stoi(fight.at("step"))));
        CHECK(waitFor([&] { return ana->frame > late + 60; }, 10000));
        CHECK(copy->frame + late / 2 > ana->frame);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        CHECK(copy->answered == 1 && ana->answered == 0);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // a copy whose game falls behind the room (a starved CPU: its connection still acks every input) holds the judging back only so long
    // (ServerConfig::copyBehindMs): then it is out, the members' quorum judges and a joiner is seated as without a copy
    TEST(servers_copy_that_falls_behind_is_out_and_judging_goes_on)
    {
        const fs::path dir = tempDir("copybehind");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();   // its game stops; its connection stays
        CHECK(waitForDiag(dir, "event=sim_gone").find("event=sim_gone") != std::string::npos);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        CHECK(ana->answered == 1 && !ana->failed && !bia->failed);
    }

    // a copy whose game runs steadily slower than the room (it hashes often, each a little later) is out once a frame the members
    // hashed has waited copyBehindMs for its hash, however often it hashes
    TEST(servers_copy_that_runs_slower_than_the_room_is_out)
    {
        const fs::path dir = tempDir("copyslow");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait(), 0u, "cfg", std::chrono::milliseconds(15));   // a third of the room's rate
        CHECK(waitForDiag(dir, "event=sim_gone").find("event=sim_gone refereed=") != std::string::npos);
        CHECK(readDiagDir(dir).find("why=behind") != std::string::npos);
        CHECK(!ana->failed && ana->client.status() == MatchClient::Status::Running);
    }

    // the copy's wait is timed by the server's own clock: a copy that stops while the room stops hashing too (here: the only member
    // stops playing) is out all the same once copyBehindMs has passed
    TEST(servers_copy_wait_runs_out_with_no_hash_arriving)
    {
        const fs::path dir = tempDir("copyquiet");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();
        const uint32_t stopped = copy->frame;
        CHECK(waitFor([&] { return ana->frame > stopped + 2 * WorldMember::kHashEvery; }));   // Ana hashed a frame the copy never will
        ana->halt();   // no hash comes after this
        CHECK(waitForDiag(dir, "event=sim_gone").find("why=behind") != std::string::npos);
    }

#ifndef _WIN32
    // the copy's process is started for real here (ServerConfig::simExe: a shell running a script in place of the game); a script in the
    // ELF's place, run by /bin/sh in the ELF's folder. POSIX only, as the child process is (wotm_child_process.hpp)
    ServerConfig realCopyConfig(const fs::path &dir, const std::string &script)
    {
        ServerConfig c = worldConfig();
        c.diagDir = (dir / "diag").string();
        c.simExe = "/bin/sh";
        c.simElf = (dir / "copy.sh").string();
        c.simIso = (dir / "game.iso").string();
        std::ofstream(c.simElf) << script;
        return c;
    }

    // a copy whose process ends is out of the fight at once (no wait for its connection to time out): judging stops waiting for its
    // hashes and a joiner's state comes from the members
    TEST(servers_copy_whose_process_ends_is_out_at_once)
    {
        const fs::path dir = tempDir("copyexit");
        ServerConfig cfg = realCopyConfig(dir, "exit 3\n");
        cfg.joinTimeoutMs = 60000;
        cfg.watchBehindMs = 60000;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitForDiag(dir / "diag", "event=sim_exit").find("event=sim_exit status=3") != std::string::npos);
        CHECK(waitForDiag(dir / "diag", "event=sim_gone").find("event=sim_gone") != std::string::npos);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->snapshotFrame.load() != MatchClient::kNoFrame; }, 10000));
        CHECK(ana->answered == 1 && !ana->failed && !bia->failed);
    }

    // a copy taken out of the fight (here: it never reached it in time) has its process stopped then, not when the match ends
    TEST(servers_copy_taken_out_of_the_fight_has_its_process_stopped)
    {
        const fs::path dir = tempDir("copydrop");
        ServerConfig cfg = realCopyConfig(dir, "trap 'echo stopped > stopped.txt; exit 0' TERM\nwhile :; do sleep 0.05; done\n");
        cfg.joinTimeoutMs = 800;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitForDiag(dir / "diag", "event=sim_gone").find("event=sim_gone") != std::string::npos);
        CHECK(waitFor([&] { return fs::exists(dir / "stopped.txt"); }, 6000));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }
#endif

    // paths given relative to the server's folder still name the same files once the copy runs in the ELF's folder
    TEST(servers_copy_gets_its_files_named_from_the_servers_folder)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.simIso = "relative/game.iso";
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        const auto env = starts.wait();
        CHECK(env.count("PS2X_CD_IMAGE") && fs::path(env.at("PS2X_CD_IMAGE")).is_absolute() &&
              fs::path(env.at("PS2X_CD_IMAGE")) == fs::current_path() / "relative" / "game.iso");
        CHECK(!ana->failed);
    }

    // a seat's kills and deaths in a player's summary are the ones from the frames that player held it: a joiner who takes a bot's seat
    // does not get the bot's
    TEST(servers_copy_score_in_a_joiners_summary_counts_from_its_takeover)
    {
        const fs::path dir = tempDir("copyscorejoin");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        const uint32_t t = bia->client.takeoverFrame();
        const size_t seat = static_cast<size_t>(bia->client.localPlayer());
        std::vector<uint16_t> kills(8, 0), deaths(8, 0);
        kills[0] = 1, kills[seat] = 3, deaths[seat] = 1;   // the bot's, before Bia's frames
        copy->client.sendScore(t - 1, kills, deaths);
        kills[seat] = 4, deaths[seat] = 3;                  // Bia's: one kill, two deaths
        copy->client.sendScore(t + 5, kills, deaths);
        CHECK(waitForDiag(dir, "event=score frame=" + std::to_string(t + 5)).size() > 0u);
        CHECK(waitFor([&] { return bia->frame > t + 30; }));   // Bia's own frames reach past both reports before she leaves
        bia->halt();
        bia->client.stop();
        CHECK(waitForDiag(dir, "event=summary player=Bia").find(" kills=1 deaths=2") != std::string::npos);
        ana->halt();
        ana->client.stop();
        CHECK(waitForDiag(dir, "event=summary player=Ana").find(" kills=1 deaths=0") != std::string::npos);
    }

    // every diagnostics period the server writes how its copy keeps up: its round trip, and how long the frames every member had
    // hashed waited for the copy's hash (what a copy on another machine adds to judging)
    TEST(servers_copy_view_reaches_the_diagnostics)
    {
        const fs::path dir = tempDir("copyview");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.diagEveryMs = 300;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait(), 0, "cfg", std::chrono::milliseconds(8));   // a little slower than Ana: frames wait for it
        CHECK(waitFor([&] { return copy->frame > 120; }, 10000));
        std::string line = waitForDiag(dir, "event=copy_view");
        line = line.substr(line.find("event=copy_view"));
        line = line.substr(0, line.find('\n'));
        const auto kv = p::keyValues(p::words(line));
        CHECK(kv.count("rtt_ms") && kv.count("hash_wait_avg_ms") && kv.count("hash_wait_max_ms") && kv.count("frames"));
        CHECK(kv.count("hash_wait_max_ms") && std::atof(kv.at("hash_wait_max_ms").c_str()) >= std::atof(kv.at("hash_wait_avg_ms").c_str()));
        CHECK(!ana->failed && !copy->failed);
    }

    // ---- The copy host: the server's copy on another machine (docs/investigacoes/2026-12-07/on-demand-copy) ----

    const std::string kCopySecret = "a-test-secret-of-the-copy-host-0123";

    // a server with no game of its own that takes copy hosts proving the test secret on its copy port (loopback here); with no host
    // connected its world fights have no copy (the clock tests with no copy use it on every platform)
    ServerConfig hostedCopyConfig(const fs::path &dir)
    {
        ServerConfig c = worldConfig();
        c.diagDir = (dir / "diag").string();
        c.copySecret = kCopySecret;
        c.copyBind = "127.0.0.1";
        c.copyPort = freePort();
        return c;
    }

#ifndef _WIN32
    const std::string kHostNonce = "0123456789abcdef0123456789abcdef";   // what a test's hand-made copy host sends in COPYHOST

    // the copy host's "game": /bin/sh running a script in the ELF's place. This one writes the environment it got, then runs until
    // SIGTERM, which it notes in stopped.txt
    const std::string kHostedCopyScript = "env > env.tmp && mv env.tmp env.txt\ntrap 'echo stopped > stopped.txt; exit 0' TERM\n"
                                          "while :; do sleep 0.05; done\n";

    wotm_net::CopyHostConfig copyHostConfig(const ServerConfig &server, const fs::path &dir, const std::string &script,
                                  const std::string &secret = kCopySecret)
    {
        wotm_net::CopyHostConfig h;
        h.server = "localhost";   // a name, not the 127.0.0.1 the server writes: the copy's WOTM_NET must name the server as the host knows it
        h.port = server.copyPort;
        h.secret = secret;
        h.exe = "/bin/sh";
        h.elf = (dir / "copy.sh").string();
        h.iso = (dir / "host.iso").string();
        h.logDir = (dir / "log").string();
        h.retryMs = 100;
        h.log = std::getenv("WOTM_NET_TEST_LOG") != nullptr;
        std::ofstream(h.elf) << script;
        return h;
    }

    // a copy host polled on its own thread, as wotm_server --copy-host runs it; `connected`, `copies` and `idle` mirror it after every poll
    struct RunningCopyHost
    {
        wotm_net::CopyHost host;
        std::atomic<bool> stop{false}, connected{false}, idle{false};
        std::atomic<size_t> copies{0};
        std::thread thread;
        explicit RunningCopyHost(wotm_net::CopyHostConfig c) : host(std::move(c))
        {
            thread = std::thread([this] {
                while (!stop)
                {
                    host.poll(5);
                    connected = host.connected();
                    copies = host.running();
                    idle = host.idleTooLong();
                }
            });
        }
        void halt()
        {
            stop = true;
            if (thread.joinable())
                thread.join();
        }
        ~RunningCopyHost() { halt(); }
    };

    // the environment the hosted copy's script wrote (kHostedCopyScript), once it has; empty if it never does
    std::map<std::string, std::string> hostedCopyEnv(const fs::path &dir)
    {
        std::map<std::string, std::string> kv;
        if (!waitFor([&] { return fs::exists(dir / "env.txt"); }, 10000))
            return kv;
        const std::string text = readFile(dir / "env.txt");
        for (size_t at = 0, end; at < text.size(); at = end + 1)
        {
            end = std::min(text.find('\n', at), text.size());
            const std::string line = text.substr(at, end - at);
            if (const size_t eq = line.find('='); eq != std::string::npos)
                kv[line.substr(0, eq)] = line.substr(eq + 1);
        }
        return kv;
    }

    // a copy host made by hand, to do what the real one never does (go silent, ignore its orders): its link and its session
    struct HandMadeHost
    {
        LineSocket s;
        wotm_net::copyhost::Session session;
        // the server's next line with its MAC taken off ("" for none within `ms`, or one that fails); the server's pings are skipped
        std::string next(int ms)
        {
            const RunDeadline until(ms);
            std::string line;
            while (!until.passed())
            {
                if (!s.readLine(line, 50))
                    continue;
                if (!session.open("server", line))
                    return "";
                if (line != "COPY PING")
                    return line;
            }
            return "";
        }
        void ping() { s.sendLine(session.seal("host", "COPY PING")); }
    };

    // connects to the copy port and proves the test secret; false if the server did not take it
    bool proveCopyHost(HandMadeHost &h, uint16_t copyPort)
    {
        std::string line;
        if (!h.s.connect("127.0.0.1", copyPort, 2000))
            return false;
        h.s.sendLine("COPYHOST 1 " + kHostNonce);
        if (!h.s.readLine(line, 2000) || p::words(line).size() != 3u)
            return false;
        const std::string nonce = p::words(line)[1];
        h.s.sendLine("COPYPROOF " + wotm_net::copyhost::proof(kCopySecret, "host", nonce));
        h.session = wotm_net::copyhost::Session(kCopySecret, kHostNonce, nonce);
        return h.s.readLine(line, 2000) && h.session.open("server", line) && line == "COPYHOST ok";
    }

    // one try at the copy port: COPYHOST, then a proof made with `secret`; the server's last answer
    std::string copyPortTry(uint16_t copyPort, const std::string &secret)
    {
        LineSocket s;
        std::string line;
        if (!s.connect("127.0.0.1", copyPort, 2000))
            return "no connection";
        s.sendLine("COPYHOST 1 " + kHostNonce);
        if (!s.readLine(line, 2000) || p::words(line).size() != 3u)
            return line;
        s.sendLine("COPYPROOF " + wotm_net::copyhost::proof(secret, "host", p::words(line)[1]));
        return s.readLine(line, 2000) ? line : "no answer";
    }

    // a server with no game of its own runs its copy of a world fight on a copy host that proved the secret: the host starts the game
    // there with the fight's environment, pointed back at the server as the host names it and with the host's own disc, and the copy
    // plays its part as the one on the server's machine does (the only donor)
    TEST(copy_host_runs_the_servers_copy_on_its_own_machine)
    {
        const fs::path dir = tempDir("copyhost");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        const auto env = hostedCopyEnv(dir);
        CHECK(env.count("WOTM_NET") && env.at("WOTM_NET") == "localhost:" + std::to_string(cfg.port));
        CHECK(env.count("PS2X_CD_IMAGE") && env.at("PS2X_CD_IMAGE") == (dir / "host.iso").string());
        CHECK(env.count("WOTM_MATCH") && env.at("WOTM_MATCH") == fight.at("monsters") + "," + fight.at("stage"));
        CHECK(env.count("WOTM_NETSIM") && env.at("WOTM_NETSIM") == "1" && env.count("WOTM_NETTOKEN") && env.count("HOME") == 0u);
        CHECK(env.count("PWD") && fs::equivalent(env.at("PWD"), dir));   // it runs in the ELF's folder
        CHECK(fs::exists(dir / "log" / "copy-WRLD.log"));
        CHECK(waitForDiag(dir / "diag", "event=sim_start").size() > 0u);
        if (env.empty())
            return;
        auto copy = playCopy(env);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->snapshotFrame.load() != MatchClient::kNoFrame; }, 10000));
        CHECK(copy->answered == 1 && ana->answered == 0);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // the copy ends with its fight on the host too: the server tells the host, which stops the process
    TEST(copy_host_stops_the_copy_when_its_fight_ends)
    {
        const fs::path dir = tempDir("copyhoststop");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldRotateMs = 1500;
        cfg.worldVoteMs = 0;
        RunningServer rs(cfg);
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(hostedCopyEnv(dir).size() > 0u);
        CHECK(waitFor([&] { return fs::exists(dir / "stopped.txt"); }, 8000));
        CHECK(waitFor([&] { return host.copies.load() == 0u; }));
    }

    // a hosted copy whose process ends is out of the fight at once, with its exit status, as the server's own child is
    TEST(copy_host_reports_a_copy_whose_process_ends)
    {
        const fs::path dir = tempDir("copyhostexit");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        RunningCopyHost host(copyHostConfig(cfg, dir, "exit 3\n"));
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitForDiag(dir / "diag", "event=sim_exit").find("event=sim_exit status=3") != std::string::npos);
        CHECK(waitForDiag(dir / "diag", "event=sim_gone").size() > 0u);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // a host that goes away (its machine stopped) takes its copies out of their fights, which go on as without a copy; the host stops
    // what it ran as it goes
    TEST(copy_host_that_goes_away_takes_its_copy_out_of_the_fight)
    {
        const fs::path dir = tempDir("copyhostgone");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        auto host = std::make_unique<RunningCopyHost>(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host->connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(hostedCopyEnv(dir).size() > 0u);
        host.reset();
        CHECK(fs::exists(dir / "stopped.txt"));
        CHECK(waitForDiag(dir / "diag", "event=sim_exit").find("event=sim_exit status=host-gone") != std::string::npos);
        CHECK(waitForDiag(dir / "diag", "event=sim_gone").size() > 0u);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // with no host connected (its machine is still booting, or the secret is wrong) a world fight runs without a copy, still on the
    // server clock; a host that connects later runs the next fight's copy too
    TEST(copy_host_missing_leaves_the_fight_on_the_clock_without_a_copy)
    {
        const fs::path dir = tempDir("copyhostlate");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldRotateMs = 1500;
        cfg.worldVoteMs = 0;
        RunningServer rs(cfg);
        auto wrong = std::make_unique<RunningCopyHost>(copyHostConfig(cfg, dir, kHostedCopyScript, "not-the-secret-of-this-server"));
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("clock") && fight.at("clock") == "1");
        CHECK(waitForDiag(dir / "diag", "event=sim_failed").find("why=no-host") != std::string::npos);
        CHECK(!wrong->connected.load() && !fs::exists(dir / "env.txt"));
        wrong.reset();
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host.connected.load(); }));
        CHECK(waitFor([&] { return ana->client.status() == MatchClient::Status::Rejected; }, 5000));   // the rotation
        auto bia = startWorldFight(cfg, b, fight);   // the next fight
        CHECK(fight.count("clock") && fight.at("clock") == "1");
        CHECK(hostedCopyEnv(dir).size() > 0u);
    }

    // a host that connects while a world fight runs (its machine woke on the fight's first press) starts that fight's copy at once, as a
    // spectator joining mid-fight (WOTM_NETJOIN): a member sends it the fight's state, and once its hashes hold the room's it referees,
    // so the next joiner takes the copy's state (docs/investigacoes/2026-12-15/global-lag)
    TEST(copy_host_that_connects_mid_fight_gives_the_running_fight_its_copy)
    {
        const fs::path dir = tempDir("copyhostmid");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitForDiag(dir / "diag", "event=sim_failed").find("why=no-host") != std::string::npos);
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        const auto env = hostedCopyEnv(dir);   // (it waits for the copy's start)
        CHECK(env.count("WOTM_NETJOIN") && env.at("WOTM_NETJOIN") == "1");
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(dir / "diag", "event=drop_in_state_asked").find("donors=Ana") != std::string::npos);
        CHECK(waitForDiag(dir / "diag", "event=sim_referee").find("event=sim_referee") != std::string::npos);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(readDiagDir(dir / "diag").find("donors=(server)") != std::string::npos);
        const uint32_t f = std::min(ana->frame.load(), copy->frame.load()) - 10u;
        CHECK(copy->inputsOf(f) == ana->inputsOf(f));
        // its kills and deaths are never heard: they grew from a member's state, which a lone member could have made up
        copy->client.sendScore(f, {5, 0, 0, 0, 0, 0, 0, 0}, {0, 5, 0, 0, 0, 0, 0, 0});
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(readDiagDir(dir / "diag").find("event=score") == std::string::npos);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // the copy host has a port of its own on the internal address (--copy-listen): the public lobby port takes no COPYHOST, nor does a
    // browser. On the copy port only a connection that proved the secret for a nonce of its own is a host (and the server proves it
    // back for the host's nonce): a lobby line or a copy line before the proof, a second COPYHOST (another free proof of the server's),
    // a proof for another connection's nonce or the server's own proof reflected are refused and closed; so is a line with no MAC from
    // a proven host
    TEST(copy_host_must_prove_the_secret_on_its_own_connection)
    {
        const fs::path dir = tempDir("copyhostproof");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.wsPort = freePort();
        RunningServer rs(cfg);
        LineSocket lobby, stranger, twice, first, replay, honest;
        std::string line;
        CHECK(lobby.connect("127.0.0.1", cfg.port, 2000));
        lobby.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(lobby.readLine(line, 2000) && line == "ERROR copy-host-off");
        wotm_net::WsLink browser;
        std::string err;
        CHECK(browser.connect(wsUrl(cfg, "/lobby"), 2000, err));
        browser.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(readUntil(browser, "ERROR") == "ERROR copy-host-off");
        for (const std::string &early : {"HELLO " + std::to_string(p::kProtocol) + " b1", std::string("COPY EXIT x 3")})
        {
            LineSocket s;
            CHECK(s.connect("127.0.0.1", cfg.copyPort, 2000));
            s.sendLine(early);
            CHECK(s.readLine(line, 2000) && line == "ERROR copy-host-refused");
            CHECK(waitFor([&] { return !s.pump(); }, 2000));
        }
        CHECK(twice.connect("127.0.0.1", cfg.copyPort, 2000));
        twice.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(twice.readLine(line, 2000) && p::words(line).size() == 3u);
        twice.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(twice.readLine(line, 2000) && line == "ERROR copy-host-refused");
        CHECK(waitFor([&] { return !twice.pump(); }, 2000));
        CHECK(first.connect("127.0.0.1", cfg.copyPort, 2000));
        first.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(first.readLine(line, 2000));
        auto w = p::words(line);   // COPYCHALLENGE <its nonce> <the server's proof for the host's nonce>
        CHECK(w.size() == 3u && w[0] == "COPYCHALLENGE" && w[1].size() == 32u);
        CHECK(w.size() == 3u && w[2] == wotm_net::copyhost::proof(kCopySecret, "server", kHostNonce));
        const std::string nonce = w.size() == 3u ? w[1] : std::string();
        CHECK(replay.connect("127.0.0.1", cfg.copyPort, 2000));
        replay.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(replay.readLine(line, 2000) && p::words(line).size() == 3u && p::words(line)[1] != nonce);
        replay.sendLine("COPYPROOF " + wotm_net::copyhost::proof(kCopySecret, "host", nonce));   // another connection's nonce
        CHECK(replay.readLine(line, 2000) && line == "ERROR copy-host-refused");
        CHECK(waitFor([&] { return !replay.pump(); }, 2000));
        first.sendLine("COPYPROOF " + wotm_net::copyhost::proof(kCopySecret, "server", nonce));   // the server's proof, reflected
        CHECK(first.readLine(line, 2000) && line == "ERROR copy-host-refused");
        CHECK(waitFor([&] { return !first.pump(); }, 2000));
        HandMadeHost h;
        CHECK(proveCopyHost(h, cfg.copyPort));
        h.s.sendLine("COPY EXIT WRLD-1 0");   // with no MAC: not the host's
        CHECK(h.s.readLine(line, 2000) && line == "ERROR copy-host-refused");
        CHECK(waitFor([&] { return !h.s.pump(); }, 2000));
        ServerConfig plain = worldConfig();
        RunningServer other(plain);
        LineSocket asks;
        CHECK(asks.connect("127.0.0.1", plain.port, 2000));
        asks.sendLine("COPYHOST 1 " + kHostNonce);
        CHECK(asks.readLine(line, 2000) && line == "ERROR copy-host-off");
    }

    // the copy port holds a few connections (copyMaxConnections), one that has not proved itself within copyProofTimeoutMs is closed,
    // and wrong proofs are throttled: after copyProofFailures of them within copyProofWindowMs every COPYHOST is refused until the
    // window passes, the right secret's too. Each limit has its own server, and a limit that must not run out while the test works is
    // a minute: a loaded machine can take longer than a short timeout or window between two steps
    TEST(copy_port_holds_few_connections_and_throttles_wrong_proofs)
    {
        const fs::path dir = tempDir("copyhostthrottle");
        std::string line;
        {
            ServerConfig cfg = hostedCopyConfig(dir);
            cfg.copyMaxConnections = 2;
            cfg.copyProofTimeoutMs = 60000;
            RunningServer rs(cfg);
            LineSocket idle1, idle2, third;
            CHECK(idle1.connect("127.0.0.1", cfg.copyPort, 2000) && idle2.connect("127.0.0.1", cfg.copyPort, 2000));
            CHECK(third.connect("127.0.0.1", cfg.copyPort, 2000));   // the server accepts connections in the order they came
            CHECK(third.readLine(line, 5000) && line == "ERROR copy-host-busy");
        }
        {
            ServerConfig cfg = hostedCopyConfig(dir);
            cfg.copyProofFailures = 3;
            cfg.copyProofWindowMs = 60000;
            RunningServer rs(cfg);
            for (int i = 0; i < 3; ++i)
                CHECK(copyPortTry(cfg.copyPort, "not-the-secret-of-this-server") == "ERROR copy-host-refused");
            CHECK(copyPortTry(cfg.copyPort, kCopySecret) == "ERROR copy-host-busy");
        }
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.copyProofTimeoutMs = 800;
        cfg.copyProofFailures = 3;
        cfg.copyProofWindowMs = 1500;
        RunningServer rs(cfg);
        {
            LineSocket idle;
            CHECK(idle.connect("127.0.0.1", cfg.copyPort, 2000));
            CHECK(idle.readLine(line, 10000) && line == "ERROR copy-host-refused");   // its time to prove itself ran out
        }
        for (int i = 0; i < 3; ++i)
            CHECK(copyPortTry(cfg.copyPort, "not-the-secret-of-this-server") == "ERROR copy-host-refused");
        std::this_thread::sleep_for(std::chrono::milliseconds(1600));   // the window passes after the last wrong proof came back
        CHECK(copyPortTry(cfg.copyPort, kCopySecret).rfind("COPYHOST ok ", 0) == 0u);
    }

    // A refused plain-TCP connection (the copy port's caps, the lobby's) whose client already sent more than the server read gets its
    // last line all the same: the server shuts its writing half and drains instead of closing with bytes unread, which sends a reset
    // that can discard the line before the client reads it (#521, as #473 did for WebSockets)
    TEST(tcp_refusals_reach_a_client_that_already_sent_more)
    {
        const fs::path dir = tempDir("tcprefuse");
        // what the client sends at once, before it reads; then it waits so the server has refused and closed before it reads
        const auto refusedAfter = [](LineSocket &s, const std::vector<std::string> &lines) {
            for (const std::string &l : lines)
                s.sendLine(l);
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            s.sendLine("MORE bytes the server never reads");
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            std::string line;
            return s.readLine(line, 3000) ? line : std::string("nothing (reset or closed)");
        };
        {
            ServerConfig cfg = hostedCopyConfig(dir);
            cfg.copyMaxConnections = 1;
            cfg.copyProofTimeoutMs = 60000;
            RunningServer rs(cfg);
            LineSocket idle, second;
            CHECK(idle.connect("127.0.0.1", cfg.copyPort, 2000) && second.connect("127.0.0.1", cfg.copyPort, 2000));
            CHECK(refusedAfter(second, {"COPYHOST 1 " + kHostNonce}) == "ERROR copy-host-busy");
        }
        {
            ServerConfig cfg = hostedCopyConfig(dir);
            cfg.copyProofFailures = 1;
            cfg.copyProofWindowMs = 60000;
            RunningServer rs(cfg);
            CHECK(copyPortTry(cfg.copyPort, "not-the-secret-of-this-server") == "ERROR copy-host-refused");
            LineSocket s;
            CHECK(s.connect("127.0.0.1", cfg.copyPort, 2000));
            CHECK(refusedAfter(s, {"COPYHOST 1 " + kHostNonce, "COPYPROOF early"}) == "ERROR copy-host-busy");
        }
        ServerConfig cfg = testConfig();
        cfg.maxConnections = 1;
        RunningServer rs(cfg);
        LineSocket d, f;
        CHECK(hello(d, cfg.port).rfind("WELCOME", 0) == 0u);
        CHECK(f.connect("127.0.0.1", cfg.port, 2000));
        CHECK(refusedAfter(f, {"HELLO " + std::to_string(p::kProtocol) + " b1"}).rfind("ERROR server-busy", 0) == 0u);
    }

    // a refused WebSocket whose client neither reads nor closes is let go wsCloseGraceMs after the refusal, not before: the server keeps
    // reading (its writing half is shut) until then, so the client's sends go through, and afterwards they are reset (#521)
    TEST(ws_refused_peer_that_never_closes_is_evicted_at_the_deadline)
    {
        ServerConfig cfg = wsTestConfig();
        cfg.wsCloseGraceMs = 1000;
        RunningServer rs(cfg);
        LineSocket raw;   // not a WsLink, which answers the server's Close by closing its own socket
        CHECK(raw.connect("127.0.0.1", cfg.wsPort, 2000));
        const std::string upgrade = wotm_net::ws::handshakeRequest("127.0.0.1:" + std::to_string(cfg.wsPort), "/match", "dGhlIHNhbXBsZSBub25jZQ==");
        CHECK(raw.sendBytes(upgrade.data(), upgrade.size()));
        p::Join j;
        j.token = "a-token-nobody-holds", j.buildId = "b1", j.configHash = "cfg", j.name = "x";
        std::vector<uint8_t> packet{p::kControl};
        const std::vector<uint8_t> body = p::encode(j);
        packet.insert(packet.end(), body.begin(), body.end());
        const std::vector<uint8_t> frame = wotm_net::ws::encode(wotm_net::ws::kBinary, packet.data(), packet.size(), true);
        CHECK(raw.sendBytes(frame.data(), frame.size()));
        const auto refused = std::chrono::steady_clock::now();
        // it never reads and never closes; a small masked frame every 20 ms until a send fails (the server closed and reset it)
        const std::vector<uint8_t> more = wotm_net::ws::encode(wotm_net::ws::kBinary, packet.data(), 2, true);
        auto failedAt = refused;
        bool failed = false;
        while (!failed && std::chrono::steady_clock::now() - refused < std::chrono::seconds(4))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            failed = !raw.sendBytes(more.data(), more.size());
            failedAt = std::chrono::steady_clock::now();
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(failedAt - refused).count();
        CHECK(failed);
        CHECK(ms >= cfg.wsCloseGraceMs - 100 && ms < 3500);
    }

    // the host checks the server too: anything else listening at the server's address, unable to prove the secret for the host's own
    // nonce, gets no proof and starts nothing whatever it sends; and from a server that proved it the host takes only the game's own
    // variables (WOTM_*, PS2X_*), never the loader's or the shell's
    TEST(copy_host_checks_the_server_and_takes_only_the_games_variables)
    {
        const fs::path dir = tempDir("copyhostfake");
        ServerConfig cfg;
        cfg.copyPort = freePort();
        wotm_net::Listener fake;
        CHECK(fake.listen(cfg.copyPort, "127.0.0.1"));
        const std::string start = "COPY START WRLD-1 WRLD WOTM_NET=127.0.0.1:" + std::to_string(cfg.port) +
                                  " WOTM_SEED=7 PS2X_SKIP_MOVIES=1 LD_PRELOAD=/tmp/x.so DYLD_INSERT_LIBRARIES=/tmp/x.dylib HOME=/tmp";
        // one connection from the host, answered with a server proof made with `secret`; then COPYHOST ok and a start, whatever came
        auto serve = [&](const std::string &secret, std::string &proofSeen) {
            LineSocket s;
            std::string line;
            CHECK(waitFor([&] { return fake.accept(s); }, 5000));
            CHECK(s.readLine(line, 2000));
            const auto w = p::words(line);
            CHECK(w.size() == 3u && w[0] == "COPYHOST" && w[2].size() == 32u);
            s.sendLine("COPYCHALLENGE " + kHostNonce + " " + wotm_net::copyhost::proof(secret, "server", w.size() == 3u ? w[2] : ""));
            proofSeen = s.readLine(line, 1000) ? line : "";
            wotm_net::copyhost::Session session(secret, w.size() == 3u ? w[2] : "", kHostNonce);   // its lines as the server seals them
            s.sendLine(session.seal("server", "COPYHOST ok"));
            s.sendLine(session.seal("server", start));
            return s;
        };
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        std::string seen;
        {
            LineSocket impostor = serve("a-guess-at-the-secret-of-the-host", seen);
            CHECK(seen.rfind("COPYPROOF", 0) != 0u);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CHECK(!host.connected.load() && host.copies.load() == 0u && !fs::exists(dir / "env.txt"));
        }
        LineSocket server = serve(kCopySecret, seen);
        CHECK(seen == "COPYPROOF " + wotm_net::copyhost::proof(kCopySecret, "host", kHostNonce));
        const auto env = hostedCopyEnv(dir);
        CHECK(env.count("WOTM_SEED") && env.at("WOTM_SEED") == "7" && env.count("PS2X_SKIP_MOVIES"));
        CHECK(env.count("WOTM_NET") && env.at("WOTM_NET") == "localhost:" + std::to_string(cfg.port));
        CHECK(env.count("LD_PRELOAD") == 0u && env.count("DYLD_INSERT_LIBRARIES") == 0u && env.count("HOME") == 0u);
    }

    // a relay at the server's address that passes the handshake between the host and the real server can't slip in a line of its own,
    // nor play back one the server sent: every line after the handshake carries a MAC under the key both nonces made over its count,
    // and the host hangs up on one that fails
    TEST(copy_host_hangs_up_on_a_line_a_relay_slips_in)
    {
        const fs::path dir = tempDir("copyhostrelay");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        ServerConfig relayAt;
        relayAt.copyPort = freePort();
        wotm_net::Listener relay;
        CHECK(relay.listen(relayAt.copyPort, "127.0.0.1"));
        RunningCopyHost host(copyHostConfig(relayAt, dir, kHostedCopyScript));
        for (int round = 0; round < 2; ++round)   // a line of its own, then the server's COPYHOST ok played back
        {
            LineSocket fromHost, toServer;
            std::string line, ok;
            CHECK(waitFor([&] { return relay.accept(fromHost); }, 5000));
            CHECK(toServer.connect("127.0.0.1", cfg.copyPort, 2000));
            for (int i = 0; i < 2; ++i)   // COPYHOST and COPYPROOF up, COPYCHALLENGE and COPYHOST ok down
            {
                CHECK(fromHost.readLine(line, 2000));
                toServer.sendLine(line);
                CHECK(toServer.readLine(line, 2000));
                fromHost.sendLine(line);
                ok = line;
            }
            CHECK(waitFor([&] { return host.connected.load(); }));
            fromHost.sendLine(round == 0 ? "COPY START WRLD-9 WRLD WOTM_NET=127.0.0.1:" + std::to_string(cfg.port) + " WOTM_SEED=1 " +
                                               std::string(40, '0')
                                         : ok);
            CHECK(waitFor([&] { return !host.connected.load(); }));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(!fs::exists(dir / "env.txt") && host.copies.load() == 0u);
    }

    // one copy host at a time: a newer one that proves the secret (the machine restarted, its old connection not closed yet) takes over
    TEST(copy_host_newer_one_takes_over)
    {
        const fs::path dir = tempDir("copyhostnewer");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        HandMadeHost older, newer;
        CHECK(proveCopyHost(older, cfg.copyPort));
        CHECK(proveCopyHost(newer, cfg.copyPort));
        std::string line;
        CHECK(older.s.readLine(line, 2000) && line == "ERROR copy-host-replaced");
        CHECK(waitFor([&] { return !older.s.pump(); }, 2000));
        CHECK(newer.s.pump());
    }

    // the host sends a ping when it has nothing else to say, so a quiet link is not a silent one; a host that says nothing for
    // copyHostSilenceMs (its machine froze, the network dropped it without a reset) is gone at once: its copy is out of the fight and
    // the fight goes on
    TEST(copy_host_that_goes_silent_is_gone_in_seconds)
    {
        const fs::path dir = tempDir("copyhostsilent");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.copyHostPingMs = 100;
        cfg.copyHostSilenceMs = 600;
        RunningServer rs(cfg);
        {
            wotm_net::CopyHostConfig hc = copyHostConfig(cfg, dir, kHostedCopyScript);
            hc.pingMs = 100;
            hc.silenceMs = 600;
            RunningCopyHost quiet(hc);
            CHECK(waitFor([&] { return quiet.connected.load(); }));
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            CHECK(quiet.connected.load());
        }
        HandMadeHost h;
        CHECK(proveCopyHost(h, cfg.copyPort));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(h.next(5000).rfind("COPY START ", 0) == 0u);   // and from here on it says nothing
        CHECK(waitForDiag(dir / "diag", "event=sim_exit").find("event=sim_exit status=host-gone") != std::string::npos);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // the server, gone silent the same way, is gone for the host too: it hangs up and dials again
    TEST(copy_host_leaves_a_server_gone_silent)
    {
        const fs::path dir = tempDir("copyhostserversilent");
        ServerConfig cfg;
        cfg.copyPort = freePort();
        wotm_net::Listener fake;
        CHECK(fake.listen(cfg.copyPort, "127.0.0.1"));
        wotm_net::CopyHostConfig hc = copyHostConfig(cfg, dir, kHostedCopyScript);
        hc.pingMs = 100;
        hc.silenceMs = 600;
        RunningCopyHost host(hc);
        LineSocket s;
        std::string line;
        CHECK(waitFor([&] { return fake.accept(s); }, 5000));
        CHECK(s.readLine(line, 2000) && p::words(line).size() == 3u);
        const std::string hostNonce = p::words(line).size() == 3u ? p::words(line)[2] : "";
        s.sendLine("COPYCHALLENGE " + kHostNonce + " " + wotm_net::copyhost::proof(kCopySecret, "server", hostNonce));
        CHECK(s.readLine(line, 2000));
        wotm_net::copyhost::Session session(kCopySecret, hostNonce, kHostNonce);
        s.sendLine(session.seal("server", "COPYHOST ok"));
        CHECK(waitFor([&] { return host.connected.load(); }));
        CHECK(waitFor([&] { return !host.connected.load(); }, 3000));   // the fake server never says another word
    }

    // a copy that ignores SIGTERM gets one COPY KILL from the server once the grace is over, not one per tick; a copy the host never
    // reports as ended is given up after copyKillWaitMs (event=sim_abandoned)
    TEST(copy_host_retiring_copy_gets_one_kill)
    {
        const fs::path dir = tempDir("copyhostkill");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldRotateMs = 1000;
        cfg.worldVoteMs = 0;
        cfg.copyKillWaitMs = 1500;
        RunningServer rs(cfg);
        HandMadeHost h;
        CHECK(proveCopyHost(h, cfg.copyPort));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        const std::string start = h.next(5000);
        CHECK(start.rfind("COPY START ", 0) == 0u);
        const std::string id = p::words(start).size() > 2u ? p::words(start)[2] : "";
        int stops = 0, kills = 0;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(6500);
        while (std::chrono::steady_clock::now() < until)
        {
            h.ping();   // alive, but it never stops the copy nor says it ended
            const std::string line = h.next(100);
            stops += line == "COPY STOP " + id ? 1 : 0;
            kills += line == "COPY KILL " + id ? 1 : 0;
        }
        CHECK(stops == 1 && kills == 1);
        CHECK(waitForDiag(dir / "diag", "event=sim_abandoned").size() > 0u);
    }

    // a copy the host can't start comes back as COPY FAILED: the server takes it as exit status 127 and the fight goes on without it
    TEST(copy_host_that_cannot_start_the_copy_says_so)
    {
        const fs::path dir = tempDir("copyhostfailed");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        wotm_net::CopyHostConfig hc = copyHostConfig(cfg, dir, kHostedCopyScript);
        hc.exe = (dir / "no-such-game").string();
        RunningCopyHost host(hc);
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitForDiag(dir / "diag", "event=sim_exit").find("event=sim_exit status=127") != std::string::npos);
        CHECK(waitForDiag(dir / "diag", "event=sim_gone").size() > 0u);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // the host runs at most maxCopies at once, and a start whose WOTM_NET names no port is refused: both come back as COPY FAILED
    TEST(copy_host_refuses_a_bad_start_and_past_its_copies)
    {
        const fs::path dir = tempDir("copyhostlimits");
        ServerConfig cfg;
        cfg.copyPort = freePort();
        wotm_net::Listener fake;
        CHECK(fake.listen(cfg.copyPort, "127.0.0.1"));
        wotm_net::CopyHostConfig hc = copyHostConfig(cfg, dir, kHostedCopyScript);
        hc.maxCopies = 1;
        RunningCopyHost host(hc);
        LineSocket s;
        std::string line;
        CHECK(waitFor([&] { return fake.accept(s); }, 5000));
        CHECK(s.readLine(line, 2000) && p::words(line).size() == 3u);
        const std::string hostNonce = p::words(line).size() == 3u ? p::words(line)[2] : "";
        s.sendLine("COPYCHALLENGE " + kHostNonce + " " + wotm_net::copyhost::proof(kCopySecret, "server", hostNonce));
        CHECK(s.readLine(line, 2000));
        wotm_net::copyhost::Session session(kCopySecret, hostNonce, kHostNonce);
        s.sendLine(session.seal("server", "COPYHOST ok"));
        // the host's next line that is not a ping, its MAC taken off
        auto next = [&] {
            for (int i = 0; i < 100; ++i)
                if (s.readLine(line, 50) && session.open("host", line) && line != "COPY PING")
                    return line;
            return std::string();
        };
        s.sendLine(session.seal("server", "COPY START WRLD-1 WRLD WOTM_NET=nowhere WOTM_SEED=1"));
        CHECK(next().rfind("COPY FAILED WRLD-1 ", 0) == 0u);
        s.sendLine(session.seal("server", "COPY START WRLD-2 WRLD WOTM_NET=127.0.0.1:7777 WOTM_SEED=1"));
        CHECK(next().rfind("COPY STARTED WRLD-2 ", 0) == 0u);
        s.sendLine(session.seal("server", "COPY START WRLD-3 WRLD WOTM_NET=127.0.0.1:7777 WOTM_SEED=1"));
        CHECK(next().rfind("COPY FAILED WRLD-3 ", 0) == 0u);
        CHECK(host.copies.load() == 1u);
    }

    // the copy VM's own watchdog: a host that has run no copy and been asked for none for idleStopMs says so (idleTooLong), so a stop
    // that never came does not leave the VM billing; a copy running keeps it from idling
    TEST(copy_host_idle_too_long_only_with_no_copy)
    {
        const fs::path dir = tempDir("copyhostidletoolong");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        wotm_net::CopyHostConfig hc = copyHostConfig(cfg, dir, kHostedCopyScript);
        hc.idleStopMs = 700;
        RunningCopyHost host(hc);
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] { return host.copies.load() == 1u; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        CHECK(!host.idle.load());
        ana->halt();
        ana->client.stop();
        a.close();   // the world empties: the fight and its copy end
        CHECK(waitFor([&] { return host.copies.load() == 0u; }, 8000));
        CHECK(!host.idle.load());
        CHECK(waitFor([&] { return host.idle.load(); }, 3000));
    }

    // a copy host alone keeps no server busy: with nobody else connected the server polls at its idle pace
    TEST(copy_host_alone_leaves_the_server_idle)
    {
        const fs::path dir = tempDir("copyhostidle");
        ServerConfig cfg = hostedCopyConfig(dir);
        RunningServer rs(cfg);
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host.connected.load(); }));
        rs.halt();
        CHECK(rs.server.idle());
    }

    // helper: writes an executable wake script in `dir` that appends each call ("start" or "stop") to `dir/calls.log`
    fs::path writeWakeScript(const fs::path &dir, const std::string &extraBody = "")
    {
        const fs::path script = dir / "wake.sh";
        std::ofstream(script) << "#!/bin/sh\necho \"$1\" >> \"" << (dir / "calls.log").string() << "\"\n" << extraBody;
        fs::permissions(script, fs::perms::owner_all);
        return script;
    }

    std::vector<std::string> readLines(const fs::path &path)
    {
        std::vector<std::string> lines;
        std::ifstream f(path);
        for (std::string line; std::getline(f, line);)
            lines.push_back(line);
        return lines;
    }

    // --copy-wake starts the copy VM only for play: a world seat's real input (a press, a stick moved) while no copy host is connected.
    // LIST, private lobbies, rejected joins, a join or a watch on its own and a fighter sending the neutral pad never run it (an idle tab
    // or a script that joins now and then must not keep a VM up); presses within the cooldown are throttled. The cooldown is longer
    // than the test, because the server counts it from the start's launch, which the test can't see: a start that is slow to write
    // its line must not leave the test's window reaching past the cooldown
    TEST(copy_wake_starts_on_real_input_only_and_throttles)
    {
        const fs::path dir = tempDir("copywakejoin");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldBuild = "b1";
        cfg.worldStartWaitMs = 600;
        cfg.copyWake = writeWakeScript(dir).string();
        cfg.copyWakeCooldownMs = 60000;
        cfg.copyIdleSleepMs = 60000;
        RunningServer rs(cfg);

        // passive and unrelated traffic must never wake the copy VM
        LineSocket passive;
        hello(passive, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        passive.sendLine("LIST");
        CHECK(readUntil(passive, "END").size() > 0u);
        passive.sendLine("CREATE PrivLobby Priv 3");
        const std::string created = readUntil(passive, "CREATED");
        CHECK(created.size() > 8u);
        const std::string privCode = p::words(created).size() >= 2 ? p::words(created)[1] : "";
        LineSocket privGuest;
        hello(privGuest, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        privGuest.sendLine("JOIN " + privCode + " Guest 4");
        CHECK(readUntil(privGuest, "JOINED " + privCode).size() > 0u);
        // wrong build on JOIN WRLD is rejected and must not wake the VM
        LineSocket wrong;
        CHECK(joinWorld(wrong, cfg.port, "Bad", 3, "build-other").rfind("ERROR", 0) == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(readLines(dir / "calls.log").empty());

        // a watcher, and a fighter whose fight runs on the neutral pad, never wake it
        LineSocket watcher;
        CHECK(watchWorld(watcher, cfg.port, "Wes", "b1") == "JOINED WRLD");
        LineSocket fighter;
        CHECK(joinWorld(fighter, cfg.port, "Ana", 3, "b1") == "JOINED WRLD");
        std::map<std::string, std::string> fight;
        auto ana = playWorldMember(cfg, fighter, fight, {}, 100000, true);
        CHECK(waitFor([&] { return ana->frame > 60; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(readLines(dir / "calls.log").empty());

        // her first presses wake it once
        ana->idle = false;
        CHECK(waitFor([&] { return readLines(dir / "calls.log").size() == 1u; }));
        const auto afterPress = readLines(dir / "calls.log");
        CHECK(afterPress.size() == 1u && afterPress[0] == "start");

        // more presses within the cooldown do not run a second start
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        CHECK(readLines(dir / "calls.log").size() == 1u);
        CHECK(!ana->failed);
    }

    // with a copy host connected, presses never wake the copy VM, however many cooldowns pass; once the host leaves, the same
    // presses wake it
    TEST(copy_wake_never_wakes_with_a_copy_host_connected)
    {
        const fs::path dir = tempDir("copywakehost");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 300;
        cfg.copyWake = writeWakeScript(dir).string();
        cfg.copyWakeCooldownMs = 200;
        cfg.copyIdleSleepMs = 60000;
        RunningServer rs(cfg);
        auto host = std::make_unique<RunningCopyHost>(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host->connected.load(); }));

        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        CHECK(readLines(dir / "calls.log").empty());

        host.reset();
        CHECK(waitFor([&] { return !readLines(dir / "calls.log").empty(); }));
        const auto afterHost = readLines(dir / "calls.log");
        CHECK(!afterHost.empty() && afterHost[0] == "start");
        CHECK(!ana->failed);
    }

    // the sleep timer fires once after startup if nobody plays (for a restart that forgot its timer), arms when a copy host connects to
    // a world nobody plays in, is held off by real input, and stops the VM copyIdleSleepMs after the last press even with the idle
    // fighter and a watcher still in the world (a join or a watch alone never holds it off)
    TEST(copy_wake_sleeps_after_the_last_press_with_idle_members_still_in)
    {
        const fs::path dir = tempDir("copywakesleep");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 300;
        cfg.copyWake = writeWakeScript(dir).string();
        cfg.copyWakeCooldownMs = 60000;
        cfg.copyIdleSleepMs = 800;
        RunningServer rs(cfg);

        // startup idle stop fires once and then stays quiet while no copy host is connected
        CHECK(waitFor([&] { return readLines(dir / "calls.log").size() == 1u; }, 3000));
        const auto firstStop = readLines(dir / "calls.log");
        CHECK(firstStop.size() == 1u && firstStop[0] == "stop");
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        CHECK(readLines(dir / "calls.log").size() == 1u);

        // a copy host connects; a watcher comes and a fighter plays, pressing: no stop while she presses, however long
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket w;
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        std::this_thread::sleep_for(std::chrono::milliseconds(1600));
        CHECK(readLines(dir / "calls.log").size() == 1u);

        // she stops pressing but stays: the stop comes about copyIdleSleepMs later, her fight still running
        ana->idle = true;
        const auto idleFrom = std::chrono::steady_clock::now();
        CHECK(waitFor([&] { return readLines(dir / "calls.log").size() == 2u; }, 4000));
        const auto secondStop = readLines(dir / "calls.log");
        CHECK(secondStop.size() == 2u && secondStop[1] == "stop");
        CHECK(std::chrono::steady_clock::now() - idleFrom >= std::chrono::milliseconds(600));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // a failing wake script logs event=copy_wake_failed why=<reason>, lets the fight run without a copy, retries every
    // copyWakeCooldownMs while the world stays wanted, and stops retrying once nobody has played for copyIdleSleepMs
    TEST(copy_wake_logs_failure_and_retries_while_world_is_wanted)
    {
        const fs::path dir = tempDir("copywakefail");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 500;
        cfg.copyWake = writeWakeScript(dir, "echo 'ZONE_RESOURCE_POOL_EXHAUSTED' >&2\nexit 1\n").string();
        cfg.copyWakeCooldownMs = 500;
        cfg.copyIdleSleepMs = 1500;
        RunningServer rs(cfg);
        const auto starts = [&] {
            const auto calls = readLines(dir / "calls.log");
            return static_cast<size_t>(std::count(calls.begin(), calls.end(), "start"));
        };

        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitForDiag(dir / "diag", "event=copy_wake_failed why=ZONE_RESOURCE_POOL_EXHAUSTED").size() > 0u);
        CHECK(waitForDiag(dir / "diag", "event=sim_failed why=no-host").size() > 0u);
        // stays wanted -> retries start past cooldown
        CHECK(waitFor([&] { return starts() >= 2u; }, 3000));
        // she leaves: once nobody has played for copyIdleSleepMs, retries stop
        ana->halt();
        ana->client.stop();
        a.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(cfg.copyIdleSleepMs + 200));
        const size_t afterPlay = starts();
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        CHECK(starts() == afterPlay);
    }

    // cold start: first fight after wake runs without a copy (VM still booting), and once the copy host connects the next fight gets its copy
    TEST(copy_wake_first_fight_runs_without_copy_until_host_connects)
    {
        const fs::path dir = tempDir("copywakecold");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 400;
        cfg.worldRotateMs = 1500;
        cfg.worldVoteMs = 0;
        cfg.copyWake = writeWakeScript(dir).string();
        cfg.copyWakeCooldownMs = 60000;
        cfg.copyIdleSleepMs = 60000;
        RunningServer rs(cfg);

        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] { return readLines(dir / "calls.log").size() == 1u && readLines(dir / "calls.log")[0] == "start"; }));
        CHECK(waitForDiag(dir / "diag", "event=sim_failed why=no-host").size() > 0u);

        // now the copy VM finishes booting and connects; the next fight after rotation gets its copy
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host.connected.load(); }));
        ana->halt();
        ana->client.stop();
        a.close();
        LineSocket b;
        std::map<std::string, std::string> fight2;
        auto bia = startWorldFight(cfg, b, fight2);
        CHECK(waitForDiag(dir / "diag", "event=sim_start").size() > 0u);
        CHECK(hostedCopyEnv(dir).size() > 0u);
    }

    // while a copy host is connected, the server runs `<script> enforce` every copyBudgetCheckMs so a long session cannot outrun the
    // monthly hours cap; once budget-exhausted is reported, start retries back off to copyBudgetBackoffMs instead of firing every minute
    TEST(copy_wake_enforces_budget_periodically_and_backs_off_after_exhausted)
    {
        const fs::path dir = tempDir("copywakebudget");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 300;
        cfg.copyWake = writeWakeScript(dir, "if [ \"$1\" = enforce ] || [ \"$1\" = start ]; then echo 'budget-exhausted (used=75.00h/75h)' >&2; exit 1; fi\n").string();
        cfg.copyWakeCooldownMs = 200;
        cfg.copyBudgetCheckMs = 300;
        cfg.copyBudgetBackoffMs = 3000;
        cfg.copyIdleSleepMs = 60000;
        RunningServer rs(cfg);

        auto host = std::make_unique<RunningCopyHost>(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host->connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        // periodic enforce runs while the copy host is connected and logs event=copy_budget_exhausted
        CHECK(waitForDiag(dir / "diag", "event=copy_budget_exhausted why=budget-exhausted").size() > 0u);
        const auto callsAtExhaust = readLines(dir / "calls.log");
        CHECK(std::find(callsAtExhaust.begin(), callsAtExhaust.end(), "enforce") != callsAtExhaust.end());

        // copy host powers off (disconnects) while Ana keeps playing: server must back off instead of retrying start every 200 ms
        host.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        const auto callsAfterDrop = readLines(dir / "calls.log");
        const size_t starts = static_cast<size_t>(std::count(callsAfterDrop.begin(), callsAfterDrop.end(), "start"));
        CHECK(starts == 0u);
    }

    // a hung wake script (even one ignoring SIGTERM) is killed non-blockingly past copyWakeTimeoutMs and logged as why=timeout, and the
    // server stays responsive and can launch later calls once it is reaped
    TEST(copy_wake_timeout_kills_hung_script_non_blocking_and_logs_timeout)
    {
        const fs::path dir = tempDir("copywaketimeout");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 300;
        cfg.copyWake = writeWakeScript(dir, "trap '' TERM\nsleep 30\n").string();
        cfg.copyWakeCooldownMs = 60000;
        cfg.copyWakeTimeoutMs = 300;
        cfg.copyIdleSleepMs = 60000;
        RunningServer rs(cfg);

        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        // lobby stays responsive while the hung wake script is in flight and during SIGTERM -> SIGKILL escalation
        LineSocket probe;
        hello(probe, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        probe.sendLine("LIST");
        CHECK(readUntil(probe, "END").size() > 0u);
        // after copyWakeTimeoutMs (300 ms) + 1000 ms SIGKILL escalation, it is reaped and logged as why=timeout
        CHECK(waitForDiag(dir / "diag", "event=copy_wake_failed why=timeout").size() > 0u);
    }

    // even when the copy host never connects (dead or crash-looping), the server still runs `<script> enforce` periodically while
    // copyMayBeRunning_ is true so a running VM cannot bypass the monthly hours cap
    TEST(copy_wake_enforces_budget_even_when_copy_host_never_connects)
    {
        const fs::path dir = tempDir("copywakedeadhost");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 300;
        cfg.copyWake = writeWakeScript(dir, "if [ \"$1\" = enforce ]; then echo 'budget-exhausted (used=75.00h/75h)' >&2; exit 1; fi\n").string();
        cfg.copyWakeCooldownMs = 60000;
        cfg.copyBudgetCheckMs = 300;
        cfg.copyBudgetBackoffMs = 3000;
        cfg.copyIdleSleepMs = 60000;
        RunningServer rs(cfg);

        // Ana's presses run start (exits 0 -> copyMayBeRunning_ = true), and no copy host ever connects
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] {
            const auto calls = readLines(dir / "calls.log");
            return std::find(calls.begin(), calls.end(), "start") != calls.end();
        }));
        // periodic enforce still fires while copyMayBeRunning_ is true, stops the VM and logs event=copy_budget_exhausted
        CHECK(waitForDiag(dir / "diag", "event=copy_budget_exhausted why=budget-exhausted").size() > 0u);
        const auto calls = readLines(dir / "calls.log");
        CHECK(std::find(calls.begin(), calls.end(), "enforce") != calls.end());
    }

    // each `<script> enforce` reports the month's use as copy_vm.sh prints it ("ok month=<YYYY-MM> used=<h>h (<s>s) budget=<h>h ...");
    // the first report in a month at or past 50% and at or past 80% of the budget each raise a budget alert once (a log line and
    // event=copy_budget_alert), and a new month starts over
    TEST(copy_wake_alerts_at_half_and_four_fifths_of_the_monthly_budget)
    {
        const fs::path dir = tempDir("copywakealert");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldStartWaitMs = 30000;
        cfg.copyWake = writeWakeScript(dir, "if [ \"$1\" = enforce ]; then cat \"" + (dir / "use").string() + "\"; fi\n").string();
        cfg.copyWakeCooldownMs = 60000;
        cfg.copyBudgetCheckMs = 150;
        cfg.copyIdleSleepMs = 60000;
        const auto writeUse = [&](const std::string &month, const std::string &used) {
            std::ofstream(dir / "use.tmp") << "ok month=" << month << " used=" << used << "h (0s) budget=75h remaining=0.00h\n";
            fs::rename(dir / "use.tmp", dir / "use");
        };
        const auto enforces = [&] {
            const auto calls = readLines(dir / "calls.log");
            return static_cast<size_t>(std::count(calls.begin(), calls.end(), "enforce"));
        };
        const auto alerts = [&](const std::string &what) { return countOf(readDiagDir(dir / "diag"), "event=copy_budget_alert " + what); };
        writeUse("2026-12", "10.00");
        RunningServer rs(cfg);   // the VM may be running from startup: enforce runs every copyBudgetCheckMs

        CHECK(waitFor([&] { return enforces() >= 3u; }));
        CHECK(alerts("") == 0u);

        writeUse("2026-12", "40.00");
        CHECK(waitFor([&] { return alerts("pct=50 month=2026-12 used_h=40.00 budget_h=75") == 1u; }));
        size_t seen = enforces();
        CHECK(waitFor([&] { return enforces() >= seen + 3u; }));
        CHECK(alerts("pct=50") == 1u && alerts("pct=80") == 0u);

        writeUse("2026-12", "61.00");
        CHECK(waitFor([&] { return alerts("pct=80 month=2026-12 used_h=61.00 budget_h=75") == 1u; }));
        seen = enforces();
        CHECK(waitFor([&] { return enforces() >= seen + 3u; }));
        CHECK(alerts("pct=50") == 1u && alerts("pct=80") == 1u);

        writeUse("2027-01", "40.00");   // a new month: its 50% alerts again
        CHECK(waitFor([&] { return alerts("pct=50 month=2027-01") == 1u; }));
        CHECK(alerts("pct=80") == 1u);
    }
#endif

    // a watcher taken out before it reached the fight (it took too long) is refused when it comes after all, as an unknown one is
    TEST(watcher_taken_out_before_it_reached_the_fight_is_refused_when_it_comes)
    {
        ServerConfig cfg = worldConfig();
        cfg.joinTimeoutMs = 800;
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        const auto match = worldMatch(w);
        std::this_thread::sleep_for(std::chrono::milliseconds(1800));
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(wes.start(c, err));
        CHECK(waitFor([&] { return wes.status() == MatchClient::Status::Rejected; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // ---- The server clock (docs/investigacoes/2026-12-06/server-clock) ----

    ServerConfig clockConfig(CopyStarts &starts)
    {
        ServerConfig c = copyConfig(starts);
        c.serverClock = true;
        return c;
    }

    // the frames a member runs per second, over `ms` from now. After a stall of the machine (StallClock) the server seals the frames it
    // missed in a burst and the members catch up, so the window starts kSettleMs after the last stall, and one a stall fell in is
    // measured again, 4 times at most
    double framesPerSecond(const WorldMember &w, int ms)
    {
        constexpr int64_t kSettleMs = 1500;
        for (int tries = 0;; ++tries)
        {
            const int64_t settled = StallClock::get().lastStallEndMs() + kSettleMs - StallClock::nowMs();
            if (StallClock::get().lastStallEndMs() != 0 && settled > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(settled));
            const int64_t stalled = StallClock::get().stalledMs();
            const uint32_t a = w.frame;
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            const double fps = (w.frame - a) * 1000.0 / ms;
            if (StallClock::get().stalledMs() == stalled || tries == 4)
                return fps;
        }
    }

    // a world's members that join together, each with its own client options (and HELLO extras, `hellos`), all started before any waits
    // for the fight; they play once started (`play` false: the test calls WorldMember::play)
    std::vector<std::unique_ptr<WorldMember>> startWorldMembers(const ServerConfig &cfg, const std::vector<std::string> &names,
                                                                std::vector<std::unique_ptr<LineSocket>> &lines,
                                                                const std::function<void(size_t, ClientConfig &)> &options = {},
                                                                bool play = true, const std::vector<std::string> &hellos = {})
    {
        std::vector<std::unique_ptr<WorldMember>> out;
        const Due due = worldMatchDue(cfg);
        for (size_t i = 0; i < names.size(); ++i)
        {
            lines.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*lines.back(), cfg.port, names[i], static_cast<int>(i % 2 == 0 ? 3 : 2), "b1", i < hellos.size() ? hellos[i] : "") ==
                  "JOINED WRLD");
        }
        for (size_t i = 0; i < names.size(); ++i)
        {
            Member mm;
            mm.match = worldMatch(*lines[i], due);
            ClientConfig c = clientFor(cfg.port, mm);
            c.bots = p::seatList(matchField(mm.match, "bots"), 8);
            if (options)
                options(i, c);
            out.push_back(std::make_unique<WorldMember>());
            std::string err;
            CHECK(out.back()->client.start(c, err));
        }
        for (auto &m : out)
        {
            CHECK(waitStartedRunning(m->client, 5000));
            if (play)
                m->play();
        }
        return out;
    }

    // a world fight with the server clock says so in MATCH (clock=1). The server seals a frame every frame period (30 Hz here), so a
    // member runs at that pace however fast it could go, its own input comes back sealed on the frame it proposed (on time, on
    // loopback), and the copy runs the same sealed inputs
    TEST(clock_fight_runs_on_the_servers_frames)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("clock") && fight.at("clock") == "1");
        CHECK(fight.count("rbk") && fight.at("rbk") == std::to_string(cfg.rollbackDefer));   // how long a wrong stick may wait (rollback)
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        const int me = ana->client.localPlayer();
        const uint32_t from = ana->frame - 40;
        int repeats = 0;   // the test member presses a new pattern every frame: a frame that repeats the one before had no input of hers
        for (uint32_t f = from; f < from + 30; ++f)
            repeats += ana->inputsOf(f).at(static_cast<size_t>(me)) == ana->inputsOf(f - 1).at(static_cast<size_t>(me)) ? 1 : 0;
        CHECK(repeats <= 1);
        CHECK(copy->inputsOf(from) == ana->inputsOf(from) && copy->inputsOf(from + 29) == ana->inputsOf(from + 29));
        CHECK(!ana->failed && !copy->failed);
    }

    // the server's view of a member on the clock gives the shape of its proposals' slack over the last 8 s: the least, the tenth
    // percentile, the median, how many came late and how many there were (the late tail is what raises its delay)
    TEST(clock_diag_line_gives_the_slacks_tail)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        const fs::path dir = tempDir("slacktail");
        cfg.diagDir = dir.string();
        cfg.diagEveryMs = 300;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        const std::string all = waitForDiag(dir, "slack_late=");
        const size_t at = all.find("slack_min_ms=");
        CHECK(at != std::string::npos);
        const std::string line = all.substr(at, all.find('\n', at) - at);
        const auto kv = p::keyValues(p::words(line));
        CHECK(kv.count("slack_p1_ms") && kv.count("slack_p10_ms") && kv.count("slack_med_ms") && kv.count("slack_late") && kv.count("slack_n"));
        CHECK(std::stoi(kv.at("slack_n")) > 0 && std::stoi(kv.at("slack_late")) >= 0);
        CHECK(!ana->failed && !copy->failed);
    }

    // a member whose inputs reach the server 200 ms late (its uplink held back, which its round trip does not show) holds nobody back:
    // the other keeps the server's pace and a delay from its own path only. The late one's proposals come 5 frames past their seal, which
    // no slack is for (more than 2 frames: a game behind), so its delay stays within the slack's 2 frames and its inputs land on later
    // frames; all of them hold the same sealed inputs. The near member's delay is checked by what the server advised it and why (each
    // event=delay: its own path's part is what its own round trip asks, never the far one's), so a loaded machine, which makes its own
    // proposals late and adds slack, does not fail it
    TEST(clock_far_member_holds_nobody_back)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        const fs::path dir = tempDir("farmember");
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, [](size_t i, ClientConfig &c) { c.sendDelayMs = i == 1 ? 200 : 0; });
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 90; }, 15000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(4000));
        CHECK(bia->client.delayTarget() <= 4u);   // its path's 2 frames and at most the slack's 2
        const double frame = wotm_net::proto::frameMs(2);
        uint32_t anaRtt = 0;
        int anaEvents = 0;
        std::istringstream diag(readDiagDir(dir));
        for (std::string line; std::getline(diag, line);)
        {
            if (line.find("event=delay player=Ana ") == std::string::npos || line.find(" clock=1") == std::string::npos)
                continue;
            const auto kv = p::keyValues(p::words(line.substr(line.find("event="))));
            anaRtt = std::max(anaRtt, static_cast<uint32_t>(std::stoul(kv.at("rtt_level_ms"))));
            const int own = std::stoi(kv.at("to")) - std::stoi(kv.at("slack"));
            CHECK(own <= static_cast<int>(wotm_net::clock::adviseDelay(anaRtt, static_cast<uint32_t>(std::stoul(kv.at("window"))), frame)));
            CHECK(anaRtt < 150u);   // its own loopback, never Bia's 200 ms
            ++anaEvents;
        }
        if (anaEvents == 0)
            CHECK(ana->client.delay() <= 2u);   // never moved: the start's delay
        const uint32_t f = std::min(ana->frame.load(), bia->frame.load()) - 10u;
        CHECK(ana->inputsOf(f) == bia->inputsOf(f) && ana->inputsOf(f) == copy->inputsOf(f));
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // a member whose game stops for 2 s (a hitch: a garbage collection, a tab in the background) catches up at once when it comes back.
    // What it proposed while catching up came late because its game was behind, not because of its path: its delay does not move
    TEST(clock_hitch_raises_no_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return bia->frame > 90; }, 15000));   // past every member's first second: the slack counts from here
        const uint32_t before = bia->client.delayTarget();
        bia->halt();
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        bia->stop = false;
        bia->play();
        uint32_t most = before;
        for (int k = 0; k < 200; ++k)   // 4 s: the catch-up, and what the advice makes of it
        {
            most = std::max(most, bia->client.delayTarget());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(most == before);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // a member whose game runs just under real time (33 ms of sleep a frame, plus its loop, against a 33.3 ms frame) slips behind the
    // sealed frames by a frame every second or so: its proposals come later and later, which no delay helps, so its delay does not move
    TEST(clock_game_just_under_real_time_raises_no_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        // past every member's first second (the slack counts from there) and then Pace's kSpan plus kRecent (3.5 s, 105 frames): the
        // server sees a slip only from there, and a game slow enough (an emulated build) is late within half a second of slowing down
        CHECK(waitFor([&] { return bia->frame > 150; }, 15000));
        const uint32_t before = bia->client.delayTarget();
        bia->halt();
        bia->stop = false;
        bia->pace = std::chrono::milliseconds(33);
        bia->play();
        uint32_t most = before;
        for (int k = 0; k < 400; ++k)   // 8 s: about 10 frames of slip, past the frames its delay had to spare
        {
            most = std::max(most, bia->client.delayTarget());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(most == before);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // the same slip in the fight's first seconds, half a second past the warmup (the server's history of her lag is that young), at an
    // exact rate (a frame every 35 ms against 33.3: 95%, a frame of slip every 0.7 s), so her lag passes through the frames where her
    // proposals are late but she is not yet behind while that history is still short. The server sees the slip on the history it has, so
    // her delay still does not move
    TEST(clock_game_slowing_in_the_first_seconds_raises_no_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return bia->frame > 45; }, 15000));   // the warmup is every member's first second (30 frames and the delay)
        const uint32_t before = bia->client.delayTarget();
        bia->halt();
        bia->stop = false;
        bia->period = std::chrono::milliseconds(35);
        bia->play();
        uint32_t most = before;
        for (int k = 0; k < 400; ++k)   // 8 s: about 11 frames of slip
        {
            most = std::max(most, bia->client.delayTarget());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(most == before);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // the same member with a rollback window of 3 (it runs up to 3 frames past its newest sealed one): its lag passes its delay by up to
    // its window before it reads as behind, and its proposals are late there. Only the slip (its least lag rising) says they are no
    // slack, so its delay still does not move
    TEST(clock_game_just_under_real_time_with_a_window_raises_no_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        bia->client.setBudget(3);
        bia->ahead = 3;   // runs past its confirmed inputs by its window, as the game does with rollback
        CHECK(waitFor([&] { return bia->frame > 90; }, 15000));   // past every member's first second: the slack counts from here
        std::this_thread::sleep_for(std::chrono::milliseconds(3000));   // the window's lower delay advised and reached
        const uint32_t before = bia->client.delayTarget();
        bia->halt();
        bia->stop = false;
        bia->pace = std::chrono::milliseconds(33);
        bia->play();
        uint32_t most = before;
        for (int k = 0; k < 400; ++k)   // 8 s: about 10 frames of slip
        {
            most = std::max(most, bia->client.delayTarget());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(most == before);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // the delay advice waits for every member's first second of the fight, as in lockstep: on the clock every seat's frames are sealed
    // whether its member runs or not, so a member still loading holds it back by what it proposed. Here Ana's uplink is held back 100 ms
    // (its proposals 2 frames late, so its slack raises its delay once advised) while Bia has not started (the clock starts without it);
    // the server advises Ana another delay only once Bia played
    TEST(clock_delay_advice_waits_for_every_members_first_second)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockStartWaitMs = 500;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        std::vector<std::unique_ptr<WorldMember>> ms;
        const Due due = worldMatchDue(cfg);
        for (const char *name : {"Ana", "Bia"})
        {
            lines.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*lines.back(), cfg.port, name, 3) == "JOINED WRLD");
        }
        for (size_t i = 0; i < 2; ++i)
        {
            Member mm;
            mm.match = worldMatch(*lines[i], due);
            ClientConfig c = clientFor(cfg.port, mm);
            c.bots = p::seatList(matchField(mm.match, "bots"), 8);
            c.sendDelayMs = i == 0 ? 100 : 0;
            ms.push_back(std::make_unique<WorldMember>());
            std::string err;
            CHECK(ms.back()->client.start(c, err));
        }
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitStartedRunning(ana->client, 5000) && waitStartedRunning(bia->client, 5000));
        auto copy = playCopy(starts.wait());
        const uint32_t startDelay = ana->client.delayTarget();
        ana->play();
        std::this_thread::sleep_for(std::chrono::milliseconds(6000));
        CHECK(ana->client.delayTarget() == startDelay);
        bia->play();
        CHECK(waitFor([&] { return ana->client.delayTarget() > startDelay; }, 15000));
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // ServerConfig::clockOwnStart: the advice no longer waits for every member's first second, only for the member's own. Ana's uplink is
    // held back 100 ms (its slack raises its delay once advised) while Bia has not started: Ana gets another delay without Bia
    TEST(clock_own_start_advice_waits_only_for_the_members_own_first_second)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockStartWaitMs = 500;
        cfg.clockOwnStart = true;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        std::vector<std::unique_ptr<WorldMember>> ms;
        const Due due = worldMatchDue(cfg);
        for (const char *name : {"Ana", "Bia"})
        {
            lines.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorld(*lines.back(), cfg.port, name, 3) == "JOINED WRLD");
        }
        for (size_t i = 0; i < 2; ++i)
        {
            Member mm;
            mm.match = worldMatch(*lines[i], due);
            ClientConfig c = clientFor(cfg.port, mm);
            c.bots = p::seatList(matchField(mm.match, "bots"), 8);
            c.sendDelayMs = i == 0 ? 100 : 0;
            ms.push_back(std::make_unique<WorldMember>());
            std::string err;
            CHECK(ms.back()->client.start(c, err));
        }
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitStartedRunning(ana->client, 5000) && waitStartedRunning(bia->client, 5000));
        auto copy = playCopy(starts.wait());
        const uint32_t startDelay = ana->client.delayTarget();
        ana->play();
        CHECK(waitFor([&] { return ana->client.delayTarget() > startDelay; }, 8000));
        bia->play();
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // the fight's start delay covers its farthest member (proto::startDelay); with ServerConfig::clockOwnStart each member on the clock
    // starts at its own (clock::adviseDelay of its own round trip), so a far member's start costs the others nothing. Bia is 250 ms away
    std::pair<uint32_t, uint32_t> startDelaysWithAFarMember(bool ownStart, uint32_t forcedDelay = 0)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockOwnStart = ownStart;
        cfg.forcedDelay = forcedDelay;
        RunningServer rs(cfg);
        rs.server.setTestRtt(250, 1);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        auto copy = playCopy(starts.wait());
        const uint32_t shared = ms[1]->client.delayTarget();
        // Ana's lowest target over 1.5 s before anyone plays: no first second, so no advice, only what the start gives
        uint32_t least = shared;
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500); std::chrono::steady_clock::now() < until;)
        {
            least = std::min(least, ms[0]->client.delayTarget());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(!ms[0]->failed && !ms[1]->failed && !copy->failed);
        return {shared, least};
    }

    TEST(clock_own_start_member_starts_at_its_own_delay)
    {
        const auto [shared, least] = startDelaysWithAFarMember(true);
        CHECK(shared >= 4u);   // proto::startDelay: half of 3 + 250 ms and the margin, at 30 Hz
        CHECK(least == 2u);    // Ana's own: the floor
    }

    TEST(clock_start_delay_is_the_farthest_members_without_own_start)
    {
        const auto [shared, least] = startDelaysWithAFarMember(false);
        CHECK(shared >= 4u);
        CHECK(least == shared);
    }

    // a forced delay (--forced-delay) wins over the own start: every member plays at it
    TEST(clock_own_start_keeps_a_forced_delay)
    {
        const auto [shared, least] = startDelaysWithAFarMember(true, 6);
        CHECK(shared == 6u && least == 6u);
    }


    // members whose games all run their first fight frames at once start the clock then, not at ServerConfig::clockStartWaitMs: the
    // wait is for a late member only
    TEST(clock_starts_when_every_member_ran_its_first_frame)
    {
        const fs::path dir = tempDir("clockready");
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.diagDir = (dir / "diag").string();
        cfg.worldStartWaitMs = 600;
        cfg.clockStartWaitMs = 8000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        auto copy = playCopy(starts.wait());
        for (auto &m : ms)
            m->play();
        const std::string started = waitForDiag(dir / "diag", "event=clock_start");
        CHECK(started.find("all=1") != std::string::npos);
        const size_t at = started.find(" ms=");
        CHECK(at != std::string::npos && std::atoi(started.c_str() + at + 4) < 2000);
        CHECK(!ms[0]->failed && !ms[1]->failed && !copy->failed);
    }
    // a member whose first fight frame takes long to draw (a page drawing in software blocks its game on its first draw) sends its
    // first proposal at once, then nothing until that frame is drawn. The clock waits for every member's first frame at most
    // ServerConfig::clockStartWaitMs (3 s; 1 s here) and then starts without the late one, so the others are not held back; the late
    // one is not taken out for its start (its grace and the time it may trail count from its own first frame) and catches up
    TEST(clock_start_waits_a_little_for_a_late_first_frame)
    {
        CHECK(ServerConfig{}.clockStartWaitMs == 3000);
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockStartWaitMs = 1000;   // under the test member's 3 s wait for a frame (Ana waits for the clock's first frames)
        // counted from the clock's start, grace and trail would end before Bia's first frame (12 s); counted from that frame, the
        // grace is her time to catch up 12 s of frames, which a loaded machine's member loop takes seconds over
        cfg.clockGraceMs = 8000;
        cfg.clockBehindMs = 1000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        bia->firstFrameDelay = std::chrono::milliseconds(12000);
        ana->play();
        bia->play();
        CHECK(waitFor([&] { return ana->frame > 60; }, 5000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(waitFor([&] { return bia->frame > 300 && bia->frame + 30 > ana->frame; }, 20000));   // drawing again, caught up
        // past its grace and the time it may trail
        std::this_thread::sleep_for(std::chrono::milliseconds(cfg.clockGraceMs + cfg.clockBehindMs));
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // a member whose game never runs its first fight frame (it proposed the first and nothing after) does not hold the clock either,
    // and is taken out ServerConfig::clockStartTimeoutMs after the start; the fight goes on
    TEST(clock_member_whose_game_never_starts_the_fight_is_taken_out)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockStartWaitMs = 1000;
        cfg.clockStartTimeoutMs = 4000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        bia->firstFrameDelay = std::chrono::milliseconds(60000);
        ana->play();
        bia->play();
        CHECK(waitFor([&] { return ana->frame > 60; }, 5000));
        CHECK(waitFor([&] { return bia->client.status() == MatchClient::Status::Rejected; }, 8000));
        CHECK(bia->client.message().find("did not start the fight") != std::string::npos);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // the server stalls (its own CPU) for longer than a member may trail: on waking it seals the overdue frames at once, the members
    // get them in a burst and catch up, and nobody is taken out for the server's own stall
    TEST(clock_server_stall_takes_nobody_out)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        rs.pauseMs = 2500;
        std::this_thread::sleep_for(std::chrono::milliseconds(5000));
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed);
    }

    // waitAcked on the clock waits for the server to have this player's proposals
    TEST(clock_wait_acked_waits_for_the_proposals)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        Member mm;
        mm.match = worldMatch(a);
        ClientConfig c = clientFor(cfg.port, mm);
        c.bots = p::seatList(mm.match.at("bots"), 8);
        c.sendDelayMs = 300;
        MatchClient ana;
        std::string err;
        CHECK(ana.start(c, err) && waitStartedRunning(ana, 5000));
        CHECK(ana.pushSample(pressed(0x10)) != MatchClient::kNoFrame);
        CHECK(!ana.waitAcked(50));
        CHECK(ana.waitAcked(3000));
    }

    // a member whose game stops (its connection stays) holds nobody back either, and once it is ServerConfig::clockBehindMs behind the
    // server's frames it is taken out as today's holdback takes out one that holds the match back
    TEST(clock_member_who_stops_is_taken_out_once_behind_and_the_fight_goes_on)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        bia->halt();
        const double fps = framesPerSecond(*ana, 1000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(waitFor([&] { return bia->client.status() == MatchClient::Status::Rejected; }, 6000));
        CHECK(bia->client.message().find("could not keep up") != std::string::npos);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // ---- The server clock with no copy (its host asleep or still booting: docs/investigacoes/2026-12-15/global-lag) ----

    // a world fight that starts with no copy host connected runs on the server clock all the same: Bia's round trip climbing to 600 ms
    // raises her own delay to the cap and nobody else's. Ana keeps the server's pace and a delay from her own path (in lockstep both
    // would get half of Bia's round trip, 10 frames, and Ana would wait for Bia's inputs)
    TEST(clock_without_a_copy_far_member_raises_nobody_elses_delay)
    {
        const fs::path dir = tempDir("clocknocopy");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitForDiag(dir / "diag", "event=sim_failed").find("why=no-host") != std::string::npos);
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        rs.server.setTestRtt(600, bia->client.localPlayer());
        CHECK(waitFor([&] { return bia->client.delayTarget() >= 15u; }, 8000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(ana->client.delayTarget() <= 4u);   // its loopback path and at most the slack's 2
        std::istringstream diag(readDiagDir(dir / "diag"));
        for (std::string line; std::getline(diag, line);)   // every delay Ana was given came from her own round trip, on the clock
            if (line.find("event=delay player=Ana ") != std::string::npos)
            {
                const auto kv = p::keyValues(p::words(line.substr(line.find("event="))));
                CHECK(line.find(" clock=1") != std::string::npos && std::stoul(kv.at("rtt_level_ms")) < 150u);
            }
        rs.server.setTestRtt(0);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed);
    }

    // with no copy there is no stream to demote a member to: one whose game stops is taken out once it is clockBehindMs (5 s) behind
    // the sealed frames, and the other keeps the server's pace all along
    TEST(clock_without_a_copy_member_behind_is_taken_out)
    {
        const fs::path dir = tempDir("clocknocopybehind");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.thinStream = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        const auto halted = std::chrono::steady_clock::now();
        bia->halt();
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(waitFor([&] { return bia->client.status() == MatchClient::Status::Rejected; }, 9000));
        CHECK(std::chrono::steady_clock::now() - halted >= std::chrono::milliseconds(cfg.clockBehindMs - 500));
        CHECK(bia->client.message().find("could not keep up") != std::string::npos && bia->client.demotedAt() == MatchClient::kNoFrame);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // a joiner of a clock fight with no copy gets the fight's state from a member, as in lockstep, and takes its bot's seat
    TEST(clock_without_a_copy_joiner_takes_its_seat_from_a_member)
    {
        const fs::path dir = tempDir("clocknocopyjoin");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("clock") && fight.at("clock") == "1");
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitForDiag(dir / "diag", "event=drop_in_state_asked").find("donors=Ana") != std::string::npos);
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        const uint32_t t = bia->client.takeoverFrame();
        const size_t seat = static_cast<size_t>(bia->client.localPlayer());
        CHECK(waitFor([&] { return ana->frame > t + 20; }, 10000));
        CHECK(ana->inputsOf(t - 1).at(seat).bot() && !ana->inputsOf(t + 10).at(seat).bot());
        CHECK(!ana->failed && !bia->failed);
    }

    // ---- The server clock in a private lobby (ServerConfig::privateClock, #525) ----

    ServerConfig privateClockConfig(bool privateClock)
    {
        ServerConfig c = testConfig();
        c.serverClock = true;
        c.privateClock = privateClock;
        return c;
    }

    // a private lobby's match (formMatch: Ana hosts, the others join by code), its members at `wires` (none given: the current level),
    // each a WorldMember that plays once started; `before` sets the i-th up before its client starts
    std::vector<std::unique_ptr<WorldMember>> startPrivateMembers(const ServerConfig &cfg, const std::vector<std::string> &names,
                                                                  std::vector<std::unique_ptr<Member>> &lobby, std::vector<int> wires = {},
                                                                  const std::function<void(size_t, WorldMember &, ClientConfig &)> &before = {})
    {
        std::vector<int> monsters;
        std::vector<std::string> hellos;
        for (size_t i = 0; i < names.size(); ++i)
        {
            monsters.push_back(i % 2 == 0 ? 3 : 2);
            hellos.push_back("wire=" + std::to_string(i < wires.size() ? wires[i] : p::kWire));
        }
        lobby = formMatch(cfg.port, names, monsters, 1, "b1", 0, hellos);
        std::vector<std::unique_ptr<WorldMember>> out;
        for (auto &m : lobby)
        {
            out.push_back(std::make_unique<WorldMember>());
            ClientConfig c = clientFor(cfg.port, *m);
            if (before)
                before(out.size() - 1u, *out.back(), c);
            std::string err;
            CHECK(out.back()->client.start(c, err));
        }
        for (auto &w : out)
        {
            CHECK(waitStartedRunning(w->client, 5000));
            w->play();
        }
        return out;
    }

    // the command line's rules on the clock (Server::clockArgsError): --server-clock needs the server's copy, unless --private-clock asks
    // for it in private matches only (which have no copy): a world (--world) on the clock always needs a copy; --private-clock needs
    // --server-clock
    TEST(private_clock_command_line_rules)
    {
        ServerConfig c;
        CHECK(Server::clockArgsError(c).empty());
        c.serverClock = true;
        CHECK(Server::clockArgsError(c).find("needs --sim-exe or --copy-secret-file") != std::string::npos);
        c.simExe = "wotm";
        CHECK(Server::clockArgsError(c).empty());
        c.simExe.clear(), c.privateClock = true;
        CHECK(Server::clockArgsError(c).empty());   // the clock with no copy, for private matches only
        c.world = true;
        CHECK(Server::clockArgsError(c).find("needs --sim-exe or --copy-secret-file") != std::string::npos);   // a world needs its copy
        c.copySecret = "0123456789abcdef";
        CHECK(Server::clockArgsError(c).empty());
        c.copySecret.clear(), c.world = false, c.serverClock = false;
        CHECK(Server::clockArgsError(c).find("--private-clock needs --server-clock") != std::string::npos);
    }

    // without ServerConfig::privateClock a private match plays lockstep, with --server-clock on (the world's only)
    TEST(private_clock_off_private_match_stays_lockstep)
    {
        ServerConfig cfg = privateClockConfig(false);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby);
        CHECK(lobby[0]->match.count("clock") == 0u && lobby[1]->match.count("clock") == 0u);
        CHECK(!ms[0]->failed && !ms[1]->failed);
    }

    // with it a private match whose members all know the clock runs on the server's frames (MATCH clock=1): a 2-player match at 60 Hz,
    // both members on the same sealed inputs
    TEST(private_clock_match_runs_on_the_servers_frames)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(lobby[0]->match.count("clock") && lobby[0]->match.at("clock") == "1");
        CHECK(waitFor([&] { return ana->frame > 120 && bia->frame > 120; }, 10000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 48.0 && fps < 72.0);
        const uint32_t f = std::min(ana->frame.load(), bia->frame.load()) - 10u;
        CHECK(ana->inputsOf(f) == bia->inputsOf(f));
        CHECK(!ana->failed && !bia->failed);
    }

    // a friend whose round trip climbs to 600 ms raises its own delay and nobody else's, and the others keep the server's pace (in
    // lockstep both would get half of its round trip, and every frame would wait for its inputs)
    TEST(private_clock_far_member_raises_nobody_elses_delay)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia", "Cy"}, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get(), *cy = ms[2].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60 && cy->frame > 60; }, 10000));
        rs.server.setTestRtt(600, bia->client.localPlayer());
        CHECK(waitFor([&] { return bia->client.delayTarget() >= 10u; }, 8000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);   // 3 players: 30 Hz
        CHECK(ana->client.delayTarget() <= 4u && cy->client.delayTarget() <= 4u);   // their loopback path and at most the slack's 2
        rs.server.setTestRtt(0);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !cy->failed);
    }

    // the same in a 2-player match, at 60 Hz: the delay is in frames of 16.7 ms (clock::adviseDelay), so the far friend's is higher still
    // (at most clock::kMaxDelayFrames, 250 ms here) and the other's stays at its loopback path
    TEST(private_clock_far_member_at_60_hz_raises_nobody_elses_delay)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 120 && bia->frame > 120; }, 10000));
        rs.server.setTestRtt(600, bia->client.localPlayer());
        CHECK(waitFor([&] { return bia->client.delayTarget() >= 14u; }, 8000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 48.0 && fps < 72.0);   // 2 players: 60 Hz
        CHECK(ana->client.delayTarget() <= 4u);
        rs.server.setTestRtt(0);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed);
    }

    // a friend whose game stops holds nobody back, and once it has been behind the server's frames for ServerConfig::clockLoadMs it is
    // taken out (no bot takes a private seat: it plays neutral) while the others play on at the server's pace
    TEST(private_clock_member_behind_is_taken_out_and_the_match_goes_on)
    {
        ServerConfig cfg = privateClockConfig(true);
        cfg.clockBehindMs = 1000;
        cfg.clockLoadMs = 1000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia", "Cy"}, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get(), *cy = ms[2].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60 && cy->frame > 60; }, 10000));
        // stopped on a frame whose input presses something (a member presses frame & 0xFF; 0 would be neutral, like the drop's)
        CHECK(waitFor([&] { const uint32_t b = bia->frame & 0xFFu; return b > 20u && b < 200u; }, 10000));
        bia->halt();
        const uint32_t biaLast = bia->frame;
        const double fps = framesPerSecond(*ana, 1000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(waitFor([&] { return bia->client.status() == MatchClient::Status::Rejected; }, 6000));
        CHECK(bia->client.message().find("could not keep up") != std::string::npos);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30 && cy->frame > at + 30; }));
        const uint32_t f = std::min(ana->frame.load(), cy->frame.load()) - 10u;
        CHECK(ana->inputsOf(f) == cy->inputsOf(f));
        const auto seats = ana->inputsOf(f), stopped = ana->inputsOf(biaLast + 20u);
        const size_t biaSeat = static_cast<size_t>(bia->client.localPlayer());
        CHECK(biaSeat < stopped.size() && stopped[biaSeat] != PadState{});   // while stopped its seat repeats its last input
        CHECK(biaSeat < seats.size() && seats[biaSeat] == PadState{});   // taken out: its seat plays neutral, not that input or a bot's
        CHECK(ana->client.status() == MatchClient::Status::Running && cy->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !cy->failed);
    }

    // a friend whose game stops for a stage reload mid-match (REBUILD LEVEL: lockstep waited for it) keeps its seat for
    // ServerConfig::clockLoadMs, longer than the world's clockBehindMs, and catches up on the frames sealed meanwhile; the others play on
    TEST(private_clock_member_reloading_keeps_its_seat_for_the_load_allowance)
    {
        ServerConfig cfg = privateClockConfig(true);
        cfg.clockBehindMs = 1000;   // the world's rule would take it out about 2 s into the stop
        cfg.clockLoadMs = 6000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia", "Cy"}, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get(), *cy = ms[2].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60 && cy->frame > 60; }, 10000));
        bia->halt();   // its game loads; its connection stays
        const uint32_t anaAt = ana->frame, cyAt = cy->frame;
        std::this_thread::sleep_for(std::chrono::milliseconds(3500));
        CHECK(bia->client.status() == MatchClient::Status::Running);
        CHECK(ana->frame > anaAt + 50u && cy->frame > cyAt + 50u);   // nobody waited for Bia (3.5 s is about 105 frames at 30 Hz)
        bia->stop = false;
        bia->pace = std::chrono::milliseconds(1);   // loaded: it runs the frames sealed meanwhile
        bia->play();
        CHECK(waitFor([&] { return bia->frame + 10u >= ana->frame.load(); }, 10000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(bia->client.status() == MatchClient::Status::Running && ana->client.status() == MatchClient::Status::Running);
        const uint32_t f = std::min({ana->frame.load(), bia->frame.load(), cy->frame.load()}) - 10u;
        CHECK(ana->inputsOf(f) == bia->inputsOf(f) && ana->inputsOf(f) == cy->inputsOf(f));
        CHECK(!ana->failed && !bia->failed && !cy->failed);
    }

    // with the allowances the server runs with (clockBehindMs 5 s, clockLoadMs 20 s: out about 25 s into a stop), a friend in a 2-player
    // match (60 Hz) whose game stops for 18 s keeps its seat and catches up on the 1,000 frames or so sealed meanwhile (the server keeps
    // every input it has not acked); the other plays on
    TEST(private_clock_member_at_60_hz_stopped_18_s_catches_up)
    {
        ServerConfig cfg = privateClockConfig(true);
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 120 && bia->frame > 120; }, 10000));
        bia->halt();
        const uint32_t anaAt = ana->frame;
        std::this_thread::sleep_for(std::chrono::milliseconds(18000));
        CHECK(ana->frame > anaAt + 500u);   // nobody waited for Bia (18 s is 1,080 frames at 60 Hz; a loaded machine runs fewer)
        CHECK(bia->client.status() == MatchClient::Status::Running);
        bia->stop = false;
        bia->pace = std::chrono::milliseconds(0);   // as fast as the frames come (a 1 ms sleep is a timer tick on Windows)
        bia->play();
        CHECK(waitFor([&] { return bia->frame + 10u >= ana->frame.load(); }, 20000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(bia->client.status() == MatchClient::Status::Running && ana->client.status() == MatchClient::Status::Running);
        const uint32_t f = std::min(ana->frame.load(), bia->frame.load()) - 10u;
        CHECK(ana->inputsOf(f) == bia->inputsOf(f));
        CHECK(!ana->failed && !bia->failed);
    }

    // ---- #124: a private match on the clock drops to 30 Hz when a member's game cannot hold 60 ----

    // the members at the switch's wire level; Bia's game runs 50 frames a second, a frame every 20 ms on a fixed schedule (a 20 ms sleep
    // after each frame runs fewer where the timer oversleeps: about 39 a second on a loaded Mac, too few to catch up at 30 Hz in time)
    std::vector<std::unique_ptr<WorldMember>> startSlowBia(const ServerConfig &cfg, std::vector<std::unique_ptr<Member>> &lobby,
                                                           std::vector<int> wires = {p::kWireStepSwitch, p::kWireStepSwitch},
                                                           bool biaSaysStepSeen = true)
    {
        return startPrivateMembers(cfg, {"Ana", "Bia"}, lobby, wires, [&](size_t i, WorldMember &w, ClientConfig &c) {
            c.wire = wires[i];
            if (i == 1u)
                w.period = std::chrono::milliseconds(20), c.sayStepSeen = biaSaysStepSeen;
        });
    }

    // the match runs at 30 Hz from a frame no member has run yet, the same one for both; then the server's frames come at 30 a second,
    // Bia keeps up with them, nobody is taken out and both run the same inputs
    TEST(step_switch_private_match_drops_to_30_hz_when_a_member_cannot_hold_60)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        uint8_t step = 0, biaStep = 0;
        CHECK(waitFor([&] { return ana->client.stepFrom(step) != MatchClient::kNoFrame; }, 20000));
        const uint32_t from = ana->client.stepFrom(step), ranThen = ana->frame;
        CHECK(step == 2u && from > ranThen);
        CHECK(waitFor([&] { return bia->client.stepFrom(biaStep) == from; }, 2000) && biaStep == 2u);
        CHECK(waitFor([&] { return ana->frame > from + 30u; }, 10000));
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(waitFor([&] { return bia->frame + 10u >= ana->frame.load(); }, 10000));   // at 30 a second Bia's 50 keep up
        const uint32_t f = std::min(ana->frame.load(), bia->frame.load()) - 5u;
        CHECK(ana->inputsOf(f) == bia->inputsOf(f));
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed);
    }

    // a client whose game cannot switch (its wire below kWireStepSwitch) takes no Step and says no StepSeen, even when its HELLO said
    // the level (#599 review): the server then holds it back from the switch frame rather than feed a 60 Hz game the 30 Hz frames
    TEST(step_switch_client_below_its_wire_takes_no_step)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby, {p::kWireStepSwitch, p::kWireStepSwitch},
                                      [](size_t i, WorldMember &w, ClientConfig &c) {
                                          c.wire = i == 0u ? p::kWireStepSwitch : p::kWireStepSwitch - 1;
                                          if (i == 1u)
                                              w.period = std::chrono::milliseconds(20);
                                      });
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        uint8_t step = 0;
        CHECK(waitFor([&] { return ana->client.stepFrom(step) != MatchClient::kNoFrame; }, 20000));
        const uint32_t from = ana->client.stepFrom(step);
        CHECK(waitFor([&] { return ana->frame > from + 30u; }, 10000));
        CHECK(bia->client.stepFrom(step) == MatchClient::kNoFrame && bia->frame < from);
    }

    // the switch frame's guarantee (#124, the game's switch relies on it): it lies past every frame a member may have run (its newest
    // inputs and the most a rollback window on the clock can be, proto::kMaxClockWindow, and kStepLeadMs more), and one that has not said
    // StepSeen gets no input it could reach that frame with on any window: one it declared may grow before the server hears of it. Bia
    // declares none and never says StepSeen: her inputs stop kMaxClockWindow + 1 frames short of it all the same
    TEST(step_switch_frame_lies_past_every_rollback_window)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby, {p::kWireStepSwitch, p::kWireStepSwitch}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        uint8_t step = 0;
        CHECK(waitFor([&] { return ana->client.stepFrom(step) != MatchClient::kNoFrame; }, 20000));
        const uint32_t from = ana->client.stepFrom(step);
        CHECK(waitFor([&] { return ana->frame > from + 30u; }, 10000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(bia->client.firstMissing() + p::kMaxClockWindow < from);   // any window she may run with stops short of it
        CHECK(!ana->failed);
    }

    // once a match switched (#124, second review), nobody below the switch's wire level comes into it: a watcher is refused with the
    // reason, both before the switch frame is sealed and after (it would never get the Step, and the inputs past the switch frame would
    // be held from it for good)
    TEST(step_switch_refuses_a_watcher_below_its_wire_once_switched)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby);
        WorldMember *ana = ms[0].get();
        const std::string code = lobby[0]->match.count("lobby") ? lobby[0]->match.at("lobby") : "";
        CHECK(code.size() == 4u);
        uint8_t step = 0;
        CHECK(waitFor([&] { return ana->client.stepFrom(step) != MatchClient::kNoFrame; }, 20000));
        const uint32_t from = ana->client.stepFrom(step);
        auto watchFrom = [&](const std::string &name) {
            LineSocket w;
            hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWireStepSwitch - 1));
            w.sendLine("WATCH " + code + " " + name);
            return readUntil(w, "ERROR");
        };
        if (ana->frame < from)   // (the switch frame not sealed yet: it lies about half a second ahead)
            CHECK(watchFrom("Wes").rfind("ERROR step-switch", 0) == 0);
        CHECK(waitFor([&] { return ana->frame > from + 30u; }, 10000));
        CHECK(watchFrom("Wil").rfind("ERROR step-switch", 0) == 0);
        CHECK(!ana->failed);
    }

    // a stopped game adds nothing to the rule, though its client keeps sending (acks, resends): Bia stopped for 9 s, no switch
    TEST(step_switch_none_while_a_member_is_stopped)
    {
        ServerConfig cfg = privateClockConfig(true);
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby, {p::kWireStepSwitch, p::kWireStepSwitch},
                                      [](size_t, WorldMember &, ClientConfig &c) { c.wire = p::kWireStepSwitch; });
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 120 && bia->frame > 120; }, 10000));
        bia->halt();
        std::this_thread::sleep_for(std::chrono::milliseconds(9000));
        uint8_t step = 0;
        CHECK(ana->client.stepFrom(step) == MatchClient::kNoFrame);
        CHECK(!ana->failed);
    }

    // down only, once a match: Bia fast again changes nothing, and no second Step comes
    TEST(step_switch_never_goes_back_up)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        uint8_t step = 0;
        CHECK(waitFor([&] { return ana->client.stepFrom(step) != MatchClient::kNoFrame; }, 20000));
        const uint32_t from = ana->client.stepFrom(step);
        bia->halt();   // (her game stops for a moment, then runs fast)
        bia->stop = false;
        bia->pace = std::chrono::milliseconds(5);
        bia->play();
        CHECK(waitFor([&] { return ana->frame > from + 150u; }, 15000));
        CHECK(ana->client.stepFrom(step) == from && step == 2u);
        const double fps = framesPerSecond(*ana, 2000);
        CHECK(fps > 24.0 && fps < 36.0);
        CHECK(!ana->failed && !bia->failed);
    }

    // a member below the switch's wire level keeps the match at 60, as before it (Bia falls behind as it did)
    TEST(step_switch_member_below_its_wire_keeps_60_hz)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby, {p::kWireStepSwitch, p::kWireStepSwitch - 1});
        WorldMember *ana = ms[0].get();
        std::this_thread::sleep_for(std::chrono::milliseconds(12000));
        uint8_t step = 0;
        CHECK(ana->client.stepFrom(step) == MatchClient::kNoFrame);
        const double fps = framesPerSecond(*ana, 1000);
        CHECK(fps > 48.0 && fps < 72.0);
    }

    // in lockstep (no private clock) nothing switches: the slow member slows the match, as before
    TEST(step_switch_none_without_the_private_clock)
    {
        ServerConfig cfg = privateClockConfig(false);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby);
        std::this_thread::sleep_for(std::chrono::milliseconds(10000));
        uint8_t step = 0;
        CHECK(ms[0]->client.stepFrom(step) == MatchClient::kNoFrame && ms[1]->client.stepFrom(step) == MatchClient::kNoFrame);
    }

    // a member that has not said StepSeen gets no input it could run the switch frame with: Bia's inputs stop short of it (by her rollback
    // window, none here) while Ana's run past it
    TEST(step_switch_holds_back_a_member_that_has_not_seen_it)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startSlowBia(cfg, lobby, {p::kWireStepSwitch, p::kWireStepSwitch}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        uint8_t step = 0;
        CHECK(waitFor([&] { return bia->client.stepFrom(step) != MatchClient::kNoFrame; }, 20000));
        const uint32_t from = bia->client.stepFrom(step);
        CHECK(waitFor([&] { return ana->frame > from + 30u; }, 10000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(bia->client.firstMissing() <= from - 1u && bia->frame < from);
        CHECK(!ana->failed);
    }

    // the world keeps its rule: a member whose game stops that long is taken out after clockBehindMs (a bot takes its seat)
    TEST(private_clock_load_allowance_is_for_private_matches_only)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.privateClock = true;
        cfg.clockBehindMs = 1000;
        cfg.clockLoadMs = 6000;
        cfg.clockGraceMs = 0;
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ms[0]->frame > 60 && ms[1]->frame > 60; }, 10000));
        ms[1]->halt();
        CHECK(waitFor([&] { return ms[1]->client.status() == MatchClient::Status::Rejected; }, 4500));
        CHECK(!ms[0]->failed);
    }

    // a member whose build is older than the clock (below proto::kWireClock) keeps the private match in lockstep, as in the world
    TEST(private_clock_member_below_the_clock_wire_keeps_lockstep)
    {
        ServerConfig cfg = privateClockConfig(true);
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<Member>> lobby;
        auto ms = startPrivateMembers(cfg, {"Ana", "Bia"}, lobby, {p::kWire, p::kWireClock - 1});
        CHECK(lobby[0]->match.count("clock") == 0u && lobby[1]->match.count("clock") == 0u);
        CHECK(!ms[0]->failed && !ms[1]->failed);
    }

    // a member sending the fight's state on a slow uplink sends no proposals while the state fills it (prod, 2026-12-15: a donor 7.9 s
    // behind, taken out right after sending, and the joiner refused). While its share of the state is on its way it is not counted
    // behind the clock: both donors stall 3 s (the limit is 1 s here), keep their seats, and the joiner gets the state
    TEST(clock_donor_on_a_slow_uplink_keeps_its_seat)
    {
        const fs::path dir = tempDir("donorslow");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        ana->answerStall = bia->answerStall = std::chrono::milliseconds(3000);
        ana->play();
        bia->play();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitForDiag(dir / "diag", "event=drop_in_state_asked").find("donors=") != std::string::npos);
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        CHECK(readDiagDir(dir / "diag").find("event=dropped") == std::string::npos);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !cy->failed);
    }

    // a donor that stalls past the transfer's timeout (snapshotTimeoutMs) is asked no more, and from then on counts behind the clock as
    // any member does: taken out. The joiner gets the state from the other member
    TEST(clock_donor_that_stalls_is_still_taken_out)
    {
        const fs::path dir = tempDir("donorstall");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 0;
        cfg.snapshotTimeoutMs = 2000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        ana->answerStall = std::chrono::milliseconds(60000);   // never sends it
        ana->play();
        bia->play();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return ana->client.status() == MatchClient::Status::Rejected; }, 15000));
        CHECK(ana->client.message().find("could not keep up") != std::string::npos);
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        CHECK(bia->client.status() == MatchClient::Status::Running && !bia->failed && !cy->failed);
    }

    // a world of 8 seats whose 2 members hold seats 1 and 2 takes 4 joiners, in seats 5 to 8: seats 3 and 4 are game players under the
    // AI, which never change hands (kFirstTakeableSeat). The 5th joiner is refused at its JOIN (world-busy), and a test's startJoiner says
    // so instead of waiting for a MATCH line that never comes
    TEST(world_joiner_past_the_takeable_seats_is_refused_at_its_join)
    {
        const fs::path dir = tempDir("fifthjoiner");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        CHECK(waitFor([&] { return ms[0]->frame > 60; }, 10000));
        std::vector<std::unique_ptr<LineSocket>> socks;
        std::vector<std::unique_ptr<WorldMember>> joiners;
        for (int k = 0; k < 4; ++k)
        {
            socks.push_back(std::make_unique<LineSocket>());
            joiners.push_back(startJoiner(cfg, *socks.back(), "J" + std::to_string(k)));
        }
        LineSocket fifth;
        std::string refused;
        try
        {
            startJoiner(cfg, fifth, "J4");
        }
        catch (const std::exception &e)
        {
            refused = e.what();
        }
        CHECK(refused.find("ERROR world-busy") != std::string::npos);
        CHECK(refused.find("the seats a joiner can take are all held") != std::string::npos);
        for (const auto &j : joiners)
            CHECK(waitFor([&] { return j->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000) && !j->failed);
    }

    // a member past the clock's limit is asked only when nobody else can send the state: when both members of a fight are behind it at
    // once (their games stopped 3 s, as an upload's stall does) as a joiner comes, the joiner is asked for the state of one of them instead
    // of being refused, and that member sends it once its game runs again
    TEST(clock_members_all_past_the_limit_still_send_the_state)
    {
        const fs::path dir = tempDir("allpast");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 60000;   // nobody is taken out while behind
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        CHECK(waitFor([&] { return ms[0]->frame > 30 && ms[1]->frame > 30; }, 10000));
        for (auto &m : ms)
            m->halt();
        std::this_thread::sleep_for(std::chrono::milliseconds(3000));   // about 90 frames behind, the limit being 30
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");   // asked while both are still stopped: both past the limit
        CHECK(waitForDiag(dir / "diag", "event=drop_in_state_asked").find("donors=") != std::string::npos);
        for (auto &m : ms)
            m->stop = false, m->play();
        CHECK(waitFor([&] { return readDiagDir(dir / "diag").find("event=drop_in_state frame=") != std::string::npos; }, 15000));
        CHECK(cy->client.status() != MatchClient::Status::Rejected && !cy->failed);
    }

    // a donor that missed snapshotTimeoutMs is asked no more for the rest of the fight, nor is a member already behind the clock: joiners
    // that keep coming do not keep a stopped game seated by asking it again. Ana's game stops for good at the first ask; a joiner comes
    // each time a state arrives, and Ana is out about the timeout plus the limit after the first ask (2 + 1 s here), not after the
    // joiners stop
    TEST(clock_donor_that_stalls_is_not_asked_again_by_later_joiners)
    {
        const fs::path dir = tempDir("donorreask");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 0;
        cfg.snapshotTimeoutMs = 2000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        ana->answerStall = std::chrono::milliseconds(120000);   // never sends it, and its game stops
        ana->play();
        bia->play();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        const auto t0 = std::chrono::steady_clock::now();
        auto out = [&] { return ana->client.status() == MatchClient::Status::Rejected; };
        auto arrived = [&] {
            const std::string d = readDiagDir(dir / "diag");
            size_t n = 0;
            for (size_t p = 0; (p = d.find("event=drop_in_state ", p)) != std::string::npos; ++p)
                ++n;
            return n;
        };
        std::vector<std::unique_ptr<LineSocket>> socks;
        std::vector<std::unique_ptr<WorldMember>> joiners;
        std::chrono::steady_clock::time_point outAt{};
        for (int k = 0; k < 4; ++k)
        {
            socks.push_back(std::make_unique<LineSocket>());
            joiners.push_back(startJoiner(cfg, *socks.back(), "J" + std::to_string(k)));
            const size_t want = static_cast<size_t>(k + 1);
            waitFor([&] {
                if (out() && outAt == std::chrono::steady_clock::time_point{})
                    outAt = std::chrono::steady_clock::now();
                return arrived() >= want;
            }, 15000);
        }
        CHECK(waitFor([&] { return out(); }, 1000));
        if (outAt == std::chrono::steady_clock::time_point{})
            outAt = std::chrono::steady_clock::now();
        CHECK(outAt - t0 < std::chrono::milliseconds(6000));   // the timeout and the limit, with room for a loaded machine
        CHECK(arrived() >= 4u && bia->client.status() == MatchClient::Status::Running && !bia->failed);
    }

    // a member whose inputs already trail the sealed frames by more than clockBehindMs (not taken out yet: that takes the limit once
    // more) is not asked for the state: it would only make the joiner wait. Ana's game stops; Cy comes 4 s later (limit 3 s)
    TEST(clock_member_past_the_limit_is_not_asked_for_the_state)
    {
        const fs::path dir = tempDir("donorpast");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 3000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        ana->halt();
        std::this_thread::sleep_for(std::chrono::milliseconds(4000));
        CHECK(ana->client.status() != MatchClient::Status::Rejected);   // past the limit, not taken out yet
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        const std::string all = waitForDiag(dir / "diag", "event=drop_in_state_asked");
        const size_t at = all.find("event=drop_in_state_asked");
        CHECK(at != std::string::npos && all.substr(at, all.find('\n', at) - at).find("Ana") == std::string::npos);
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        CHECK(bia->client.status() == MatchClient::Status::Running && !bia->failed && !cy->failed);
    }

    // a member that keeps playing but never sends the state it is asked for (it misses snapshotTimeoutMs) is not asked again by the
    // next joiner, who would only wait out the timeout once more
    TEST(clock_donor_that_missed_the_timeout_is_not_asked_again)
    {
        const fs::path dir = tempDir("donornoanswer");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        cfg.snapshotTimeoutMs = 2000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, false);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        ana->answerAsks = false;
        ana->play();
        bia->play();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        LineSocket c, d;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        auto dee = startJoiner(cfg, d, "Dee");
        CHECK(waitFor([&] { return dee->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        const std::string all = readDiagDir(dir / "diag");
        size_t asked = 0, askedAna = 0;
        for (size_t p = 0; (p = all.find("event=drop_in_state_asked", p)) != std::string::npos; ++p)
        {
            const std::string line = all.substr(p, all.find('\n', p) - p);
            ++asked;
            askedAna += line.find("donors=Ana") != std::string::npos || line.find(",Ana") != std::string::npos ? 1u : 0u;
        }
        CHECK(asked >= 3u && askedAna == 1u);   // Cy's first ask had Ana; Cy's second (without her) and Dee's did not
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !cy->failed && !dee->failed);
    }

#ifndef _WIN32   // (the copy host's stand-in runs /bin/sh)
    // the copy started when its host connects mid-fight (copy_host_that_connects_mid_fight_gives_the_running_fight_its_copy) brings back
    // what needs it: a member that falls behind is demoted to the copy's stream of its seat instead of taken out
    TEST(clock_copy_started_mid_fight_brings_back_demotion)
    {
        const fs::path dir = tempDir("copymiddemote");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.thinStream = true;
        cfg.worldStartWaitMs = 600;
        cfg.clockBehindMs = 1000;
        cfg.clockGraceMs = 0;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        const auto env = hostedCopyEnv(dir);
        CHECK(env.size() > 0u);
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(dir / "diag", "event=sim_referee").find("event=sim_referee") != std::string::npos);
        bia->halt();
        CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        CHECK(!ana->failed && !copy->failed && ana->client.status() == MatchClient::Status::Running);
    }

    // a copy started mid-fight whose state came from one member while another member votes (Bia away when the host connects, so she
    // donates nothing) never referees: the hashes do not cover all of a state, and a referee outranks the members' majority, so one
    // modified client could get the others taken out. It stays a watcher that only reports
    TEST(clock_copy_started_mid_fight_from_one_of_two_voters_never_referees)
    {
        const fs::path dir = tempDir("copymidlone");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        bia->client.setAway(true);
        CHECK(waitFor([&] { return ana->client.away(bia->client.localPlayer()); }));
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        const auto env = hostedCopyEnv(dir);
        CHECK(env.size() > 0u);
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(dir / "diag", "event=drop_in_state ").find("alike=1/1") != std::string::npos);
        CHECK(waitForDiag(dir / "diag", "event=sim_untrusted").find("event=sim_untrusted") != std::string::npos);
        CHECK(readDiagDir(dir / "diag").find("event=sim_referee") == std::string::npos);
        // a later state both send alike (for Cy) is not the one the copy loaded: it still only reports
        bia->client.setAway(false);
        CHECK(waitFor([&] { return !ana->client.away(bia->client.localPlayer()); }));
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(readDiagDir(dir / "diag").find("alike=2/2") != std::string::npos);
        const uint32_t at = copy->frame;
        CHECK(waitFor([&] { return copy->frame > at + 4 * WorldMember::kHashEvery; }, 10000));
        CHECK(readDiagDir(dir / "diag").find("event=sim_referee") == std::string::npos);
        CHECK(ana->client.status() == MatchClient::Status::Running && bia->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed && !cy->failed);
    }

    // a copy started mid-fight referees only once its matching hashes are close to the room's newest agreed frame (kCopyCaughtUpFrames):
    // one whose hashes trail by more would hold the judging back. This one's hashes come 4 hash periods late: it never referees
    TEST(clock_copy_started_mid_fight_still_behind_does_not_referee)
    {
        const fs::path dir = tempDir("copymidbehind");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        const auto env = hostedCopyEnv(dir);
        CHECK(env.size() > 0u);
        if (env.empty())
            return;
        auto copy = playCopy(env, 0, "cfg", std::chrono::milliseconds(5), p::kWire,
                             [](WorldMember &c) { c.hashLate = 4 * WorldMember::kHashEvery; });
        CHECK(waitForDiag(dir / "diag", "event=drop_in_state ").size() > 0u);
        const uint32_t at = copy->frame;
        CHECK(waitFor([&] { return copy->frame > at + 8 * WorldMember::kHashEvery; }, 10000));   // its late hashes matched the room's
        CHECK(readDiagDir(dir / "diag").find("event=sim_referee") == std::string::npos);
        CHECK(readDiagDir(dir / "diag").find("watch_state_differs") == std::string::npos);
        CHECK(!ana->failed && !copy->failed);
    }

    // a copy started mid-fight whose state differs from the room's is dropped as any watcher would be; the fight goes on without a
    // referee
    TEST(clock_copy_started_mid_fight_whose_state_differs_is_dropped)
    {
        const fs::path dir = tempDir("copymiddiffers");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = true;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        const auto env = hostedCopyEnv(dir);
        CHECK(env.size() > 0u);
        if (env.empty())
            return;
        auto copy = playCopy(env, 7);   // its hashes differ
        CHECK(waitForDiag(dir / "diag", "event=watch_state_differs").find("player=(server)") != std::string::npos);
        CHECK(readDiagDir(dir / "diag").find("event=sim_referee") == std::string::npos);
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }
#endif

    // Demotion (docs/investigacoes/2026-12-07/tier1-rollback/README.md section 8.2): a fight on the server clock with its copy and thin
    // streams, where Bia's client can play on the stream (demote=1, proto::kWireStreamFirst) and Ana's cannot
    struct DemoteFight
    {
        CopyStarts starts;
        ServerConfig cfg;
        RunningServer rs;
        std::vector<std::unique_ptr<LineSocket>> lines;
        std::vector<std::unique_ptr<WorldMember>> members;
        WorldMember *ana = nullptr, *bia = nullptr;
        std::unique_ptr<WorldMember> copy;
        static ServerConfig demoteConfig(CopyStarts &s, bool keepSeats = false)
        {
            ServerConfig c = clockConfig(s);
            c.copyStallKeepsSeats = keepSeats;
            c.thinStream = true;
            c.worldStartWaitMs = 600;
            c.clockBehindMs = 1000;
            c.clockGraceMs = 0;
            return c;
        }
        // anaHello: Ana's HELLO extras; keepSeats: ServerConfig::copyStallKeepsSeats
        explicit DemoteFight(const std::string &anaHello = "", bool keepSeats = false) : cfg(demoteConfig(starts, keepSeats)), rs(cfg)
        {
            members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {anaHello, "demote=1"});
            ana = members[0].get(), bia = members[1].get();
            copy = playCopy(starts.wait());
            CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        }
        // a hash frame a few past the copy's: the room has not judged it yet
        uint32_t ahead() const { return (static_cast<uint32_t>(copy->frame) / WorldMember::kHashEvery + 4u) * WorldMember::kHashEvery; }
    };

    // a member's pad (kStreamPad) sampled on a thin player's schedule (MatchClient::sampleDue), as its page does while it draws the stream
    const PadState kStreamPad = pressed(0x0040);
    struct StreamSampling
    {
        MatchClient &client;
        std::atomic<bool> stop{false};
        std::thread thread;
        explicit StreamSampling(MatchClient &c) : client(c)
        {
            thread = std::thread([this] {
                while (!stop)
                    if (client.sampleDue())
                        client.pushSample(kStreamPad);
                    else
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
            });
        }
        ~StreamSampling()
        {
            stop = true;
            thread.join();
        }
    };

    // a member that can play on the stream and falls behind the clock is switched to the copy's stream of its seat (Demote) instead of
    // taken out: the seat stays its own (no leave, no bot) while it samples on a thin player's schedule, and the others play on
    TEST(clock_member_behind_is_demoted_to_the_stream_not_taken_out)
    {
        DemoteFight f;
        f.bia->halt();
        CHECK(waitFor([&] { return f.bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        StreamSampling sampling(f.bia->client);
        const uint32_t at = f.copy->frame;
        CHECK(waitFor([&] { return f.copy->frame > at + 90; }, 10000));   // 3 s on the stream
        const size_t seat = static_cast<size_t>(f.bia->client.localPlayer());
        CHECK(f.bia->client.status() == MatchClient::Status::Running && f.copy->inputsOf(at + 60).at(seat) == kStreamPad);   // her samples
        CHECK(!f.bia->client.demotedForGood() && (f.copy->client.sceneSeats() & (1u << seat)) != 0u);   // the copy draws her seat
        CHECK(!f.ana->failed && !f.copy->failed && f.ana->client.status() == MatchClient::Status::Running);
    }

    // a demoted member is out of the hash quorum: the room's frames are judged without it (its hashes are a thin seat's, dropped). With
    // Ana the only member voting, a hash of hers that differs from the copy's leaves no member holding the copy's: the copy is the one out
    TEST(clock_member_demoted_holds_no_judging_back)
    {
        DemoteFight f;
        f.bia->halt();
        CHECK(waitFor([&] { return f.bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        StreamSampling sampling(f.bia->client);
        f.ana->wrongAt = f.ahead();
        CHECK(waitFor([&] { return f.copy->client.status() == MatchClient::Status::Desynced; }, 10000));   // judged: no frame waits for Bia
        CHECK(f.ana->client.status() == MatchClient::Status::Running);   // (Bia goes with the copy: a thin seat has no stream left)
    }

    // a demoted member that cannot keep even a thin player's schedule (it sends nothing) is taken out as before
    TEST(clock_member_demoted_that_stops_sampling_is_taken_out)
    {
        DemoteFight f;
        f.bia->halt();
        CHECK(waitFor([&] { return f.bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        CHECK(waitFor([&] { return f.bia->client.status() == MatchClient::Status::Rejected; }, 8000));
        CHECK(f.bia->client.message().find("could not keep up") != std::string::npos && f.ana->client.status() == MatchClient::Status::Running);
    }

    // in the same fight, a member whose client cannot play on the stream (no demote=1) is taken out as before, not demoted
    TEST(clock_member_that_cannot_be_demoted_is_taken_out)
    {
        DemoteFight f;
        f.ana->halt();
        CHECK(waitFor([&] { return f.ana->client.status() == MatchClient::Status::Rejected; }, 6000));
        CHECK(f.ana->client.demotedAt() == MatchClient::kNoFrame && f.bia->client.status() == MatchClient::Status::Running);
    }

    // joining on the stream first (promote=1) is not demotion: a client that says only that is taken out when it falls behind
    TEST(clock_member_that_only_starts_on_the_stream_is_taken_out)
    {
        DemoteFight f("promote=1");
        f.ana->halt();
        CHECK(waitFor([&] { return f.ana->client.status() == MatchClient::Status::Rejected; }, 6000));
        CHECK(f.ana->client.demotedAt() == MatchClient::kNoFrame);
    }

    // a member demoted again within 30 s of its last demotion stays on the stream for the rest of the fight (no flapping between its game
    // and the stream): a promotion then is ignored, and its hashes count for nothing
    TEST(clock_member_demoted_twice_stays_on_the_stream)
    {
        DemoteFight f;
        f.bia->halt();
        CHECK(waitFor([&] { return f.bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        const uint32_t first = f.bia->client.demotedAt();
        f.bia->stop = false;
        f.bia->play();   // its game back: it catches up and is promoted
        CHECK(waitFor([&] { return f.bia->frame + 10u > f.copy->frame; }, 10000));
        const uint32_t promoted = static_cast<uint32_t>(f.copy->frame);
        f.bia->client.promote(promoted);
        CHECK(waitFor([&] { return f.copy->frame > promoted + 4u * WorldMember::kHashEvery; }, 10000));   // its hashes checked: a member
        CHECK(!f.bia->client.demotedForGood());
        f.bia->halt();
        CHECK(waitFor([&] { return f.bia->client.demotedAt() != first; }, 6000));   // behind again, within 30 s
        CHECK(f.bia->client.demotedForGood());   // told so: no promotion is taken
        StreamSampling sampling(f.bia->client);
        const uint32_t at = (static_cast<uint32_t>(f.copy->frame) / WorldMember::kHashEvery + 4u) * WorldMember::kHashEvery;
        f.bia->client.promote(at);
        f.bia->client.sendHash(at, f.copy->hashOf(at) + 1u);
        CHECK(waitFor([&] { return f.copy->frame > at + 2u * WorldMember::kHashEvery; }, 10000));
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        CHECK(f.bia->client.status() == MatchClient::Status::Running && !f.ana->failed && !f.copy->failed);
    }

    // a member demoted and promoted back is timed from its demotion (it never joined on the stream: it was in from the start), so its
    // promotion says how long it was on the stream
    TEST(clock_member_promoted_back_is_timed_from_its_demotion)
    {
        const fs::path dir = tempDir("promotems");
        CopyStarts starts;
        ServerConfig cfg = DemoteFight::demoteConfig(starts);
        cfg.diagDir = dir.string();
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        bia->halt();
        CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        const auto demoted = std::chrono::steady_clock::now();
        bia->stop = false;
        bia->play();   // its game back: it catches up and is promoted
        CHECK(waitFor([&] { return bia->frame + 10u > copy->frame; }, 10000));
        bia->client.promote(static_cast<uint32_t>(copy->frame));
        const std::string all = waitForDiag(dir, "event=promoted player=Bia");
        const size_t at = all.find("event=promoted player=Bia");
        CHECK(at != std::string::npos);
        if (at == std::string::npos)
            return;
        const auto kv = p::keyValues(p::words(all.substr(at, all.find('\n', at) - at)));
        const long since = static_cast<long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - demoted).count());
        CHECK(kv.count("ms") && std::stol(kv.at("ms")) >= 0 && std::stol(kv.at("ms")) <= since + 1000);   // (demoted just before `demoted`)
        CHECK(!ana->failed && !copy->failed);
    }

    // a member whose build does not know the clock (wire level 5) gets today's lockstep: no clock=1 for anyone in that fight
    TEST(clock_is_off_when_a_member_is_older)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        hello(b, cfg.port, "b1", "wire=" + std::to_string(p::kWireWatch));
        b.sendLine("JOIN WRLD Bia 2");
        CHECK(readUntil(b, "") == "JOINED WRLD");
        CHECK(readUntil(a, "MATCH").find("clock=") == std::string::npos);
        CHECK(readUntil(b, "MATCH").find("clock=") == std::string::npos);
    }

    // a joiner of a clock fight takes its bot's seat as in lockstep: the seat is the bot's until its takeover frame, its own after
    TEST(clock_joiner_takes_its_seat)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        const uint32_t t = bia->client.takeoverFrame();
        const size_t seat = static_cast<size_t>(bia->client.localPlayer());
        CHECK(waitFor([&] { return ana->frame > t + 20; }, 10000));
        CHECK(ana->inputsOf(t - 1).at(seat).bot() && !ana->inputsOf(t + 10).at(seat).bot());
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // a joiner's grace counts from its takeover, not from its reservation: Bia loads for 4 s, then takes 3 s to draw its first frame of
    // its own seat; a grace counted from the reservation would end before that and take her out while she is still drawing
    TEST(clock_joiner_grace_counts_from_its_takeover)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        cfg.clockGraceMs = 5000;
        cfg.clockBehindMs = 1000;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia", 0, true, [](WorldMember &j) {
            j.loadDelay = std::chrono::milliseconds(4000);
            j.takeoverDelay = std::chrono::milliseconds(3000);
        });
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        const uint32_t t = bia->client.takeoverFrame();
        CHECK(waitFor([&] { return bia->frame > t + 150 && bia->frame + 30 > ana->frame; }, 15000));   // drawing again, caught up
        std::this_thread::sleep_for(std::chrono::milliseconds(3000));   // past its grace and the time it may trail
        CHECK(bia->client.message().find("could not keep up") == std::string::npos);
        CHECK(bia->client.status() == MatchClient::Status::Running && ana->client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }

    // a seat keeps none of its last holder's figures either: Bia declared a rollback window of 3 (its delay down to 1) and left; Cy, with
    // none, is advised what its own path needs (2 frames on loopback), not 3 less
    TEST(clock_joiner_gets_none_of_the_last_holders_figures)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        bia->client.setBudget(3);
        CHECK(waitFor([&] { return bia->client.delayTarget() == 1u; }, 10000));
        bia->halt();
        bia->client.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        uint32_t least = 99;
        for (int k = 0; k < 30; ++k, std::this_thread::sleep_for(std::chrono::milliseconds(100)))
            least = std::min(least, cy->client.delayTarget());
        CHECK(least >= 2u);
        CHECK(cy->client.status() == MatchClient::Status::Running && !ana->failed && !cy->failed && !copy->failed);
    }

    // a world member that joins after the fight was made but before it started (the others' games still loading) is a joiner too: it
    // takes its seat once the fight runs (the clock's figures for every seat are made at the start)
    TEST(clock_joiner_before_the_start_takes_its_seat)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        Member mm;
        mm.match = worldMatch(a);   // the fight is made; Ana's game has not reached it
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        const auto biaMatch = worldMatch(b);
        CHECK(biaMatch.count("join") && biaMatch.at("join") == "1");
        ClientConfig c = clientFor(cfg.port, mm);
        c.bots = p::seatList(mm.match.at("bots"), 8);
        WorldMember ana;
        std::string err;
        CHECK(ana.client.start(c, err) && waitStartedRunning(ana.client, 5000));
        ana.play();
        auto copy = playCopy(starts.wait());
        WorldMember bia;
        bia.joiner = true;
        CHECK(bia.client.start(joinerConfig(cfg, biaMatch), err) && waitStartedRunning(bia.client, 10000));
        bia.play();
        CHECK(waitFor([&] { return bia.client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(waitFor([&] { return bia.frame > bia.client.takeoverFrame() + 30; }, 10000));
        CHECK(!ana.failed && !bia.failed && !copy->failed);
    }

    // a joiner takes a seat whose last holder proposed as far ahead as the server takes before it left: none of those proposals is
    // acknowledged to the joiner, so its own start at its takeover frame and it plays the seat
    TEST(clock_joiner_gets_nothing_of_the_seats_last_holder)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame && bia->frame > bia->client.takeoverFrame() + 10; }, 15000));
        bia->ahead = 58;   // its proposals run to the lead the server takes (kClockLeadMs)
        bia->pace = std::chrono::milliseconds(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        bia->halt();
        const uint32_t biaAcked = bia->client.acked();
        bia->client.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        auto cy = startJoiner(cfg, c, "Cy");
        uint32_t ackedBefore = 0;   // the most the server acknowledged to Cy before it saw its takeover
        CHECK(waitFor([&] {
            const uint32_t acked = cy->client.acked();
            if (cy->client.takeoverFrame() != MatchClient::kNoFrame)   // read after: so that ack came before Cy saw the takeover
                return true;
            ackedBefore = std::max(ackedBefore, acked);
            return false;
        }, 15000));
        const uint32_t t = cy->client.takeoverFrame();
        // before its takeover Cy's own frames are acknowledged up to its start delay at most; the takeover's own ack (t) can come on
        // the inputs' channel before the Takeover on the control channel
        CHECK(biaAcked > 30u && (ackedBefore <= wotm_net::clock::kMaxDelayFrames || ackedBefore == t));
        const size_t seat = static_cast<size_t>(cy->client.localPlayer());
        CHECK(waitFor([&] { return ana->frame > t + 60; }, 10000));
        int repeats = 0;   // the test member presses a new pattern every frame: a frame that repeats the one before had no input of its
        for (uint32_t f = t + 20; f < t + 50; ++f)
            repeats += ana->inputsOf(f).at(seat) == ana->inputsOf(f - 1).at(seat) ? 1 : 0;
        CHECK(repeats <= 2);
        CHECK(cy->client.status() == MatchClient::Status::Running && !ana->failed && !cy->failed && !copy->failed);
    }

    // on the clock a member's own seat is a prediction until sealed: its proposal is what it predicts for that frame, and the sealed
    // stream decides. Here its uplink is held back 300 ms (9 frames) and it keeps its proposals 5 frames past the sealed ones (about
    // 170 ms), so a press proposed for frame f is made before f is sealed but arrives after: it lands on the next frame sealed after it
    // arrives, and frame f itself repeats its previous input. The samples follow the sealed frames, so a loaded machine's late wake-ups
    // cannot add up and make f sealed before the press
    TEST(clock_own_seat_is_predicted_from_its_proposal_until_sealed)
    {
        CopyStarts starts;
        ServerConfig cfg = clockConfig(starts);
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        Member mm;
        mm.match = worldMatch(a);
        ClientConfig c = clientFor(cfg.port, mm);
        c.bots = p::seatList(mm.match.at("bots"), 8);
        c.sendDelayMs = 300;
        MatchClient ana;
        std::string err;
        CHECK(c.clock && ana.start(c, err) && waitStartedRunning(ana, 5000));
        const int me = ana.localPlayer();
        // two margins: the test thread checks f within about 170 ms of the press (5 frames), and the server seals f no more than about
        // 130 ms late (the press arrives 300 ms after it is made)
        constexpr uint32_t kAhead = 5;
        const uint32_t start = ana.firstMissing();   // the neutral start frames are sealed already
        uint32_t f = MatchClient::kNoFrame, last = MatchClient::kNoFrame;
        // neutral samples (the first ones start the clock) up to kAhead past the sealed frames, at most 16 a poll (a stopped client
        // returns no frame for good), until the clock has sealed 30 frames; then the press, on the frame kAhead past them
        CHECK(waitFor([&] {
            const uint32_t sealed = ana.firstMissing();
            for (int k = 0; k < 16 && (last == MatchClient::kNoFrame || last + 1u < sealed + kAhead); ++k)
                last = ana.pushSample(PadState{});
            if (last == MatchClient::kNoFrame || last + 1u < sealed + kAhead || sealed < start + 30u)
                return false;
            f = ana.pushSample(pressed(0x10));
            return true;
        }, 5000));
        PadState got;
        CHECK(f != MatchClient::kNoFrame && !ana.arrived(me, f, got) && ana.prediction(me, f) == pressed(0x10));
        CHECK(waitFor([&] { return ana.arrived(me, f, got); }, 3000));
        CHECK(got == PadState{});   // sealed before the press arrived: the previous input repeated
        bool landed = false;
        CHECK(waitFor([&] {
            for (uint32_t g = f + 1u; g < ana.firstMissing() && !landed; ++g)
                landed = ana.arrived(me, g, got) && got == pressed(0x10);
            return landed;
        }, 3000));
    }

    // ---- Thin spectators: the copy's drawing streamed (docs/investigacoes/2026-12-06/thin-client) ----

    ServerConfig thinConfig(CopyStarts &starts)
    {
        ServerConfig c = copyConfig(starts);
        c.thinStream = true;
        return c;
    }

    // the bytes the test copy sends as the drawing of frame `f`: three parts long alone, its content tied to the frame
    std::vector<uint8_t> sceneOf(uint32_t f) { return drawingOf(f, 70000); }

    // the test copy's drawing, sent every 30 ms while it plays, as the game's copy sends each frame's (WOTM_THIN_STREAM). ownCount:
    // numbered by its own count from 1, as the game's copy numbers them (its frame counter starts again each round), not by the fight's
    struct SceneSender
    {
        std::atomic<bool> stop{false};
        std::thread thread;
        explicit SceneSender(WorldMember &copy, bool ownCount = false)
        {
            thread = std::thread([this, &copy, ownCount] {
                uint32_t n = 0;
                while (!stop)
                {
                    const uint32_t f = ownCount ? ++n : static_cast<uint32_t>(copy.frame);
                    copy.client.sendScene(f, sceneOf(f));
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
            });
        }
        ~SceneSender()
        {
            stop = true;
            thread.join();
        }
    };

    // a spectator that only draws (HELLO thin=1): its MATCH says watch=1 thin=1 and no join=1 (it needs no state)
    std::map<std::string, std::string> watchThin(const ServerConfig &cfg, LineSocket &s, const std::string &name, int wire = p::kWire)
    {
        hello(s, cfg.port, "b1", "wire=" + std::to_string(wire) + " thin=1");
        s.sendLine("WATCH WRLD " + name);
        CHECK(readUntil(s, "") == "JOINED WRLD");
        return worldMatch(s, worldMatchDue(cfg));
    }

    // with --thin-stream a spectator that asked to only draw gets the newest frame of the copy's drawing, whole, and no inputs; the copy
    // is started with WOTM_THIN_STREAM=1
    TEST(thin_spectator_gets_the_copys_drawing_and_no_inputs)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        const auto env = starts.wait();
        CHECK(env.count("WOTM_THIN_STREAM") && env.at("WOTM_THIN_STREAM") == "1");
        auto copy = playCopy(env);
        SceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        const auto match = watchThin(cfg, w, "Wes");
        CHECK(match.count("watch") && match.at("watch") == "1" && match.count("thin") && match.at("thin") == "1" && !match.count("join"));
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(wes.start(c, err) && waitStartedRunning(wes, 5000));
        const uint32_t startFrames = wes.newestFrame();   // the start delay's neutral frames, from Start
        uint32_t frame = 0, first = 0;
        std::vector<uint8_t> got;
        CHECK(waitFor([&] { return wes.takeScene(first, got); }, 5000));
        CHECK(got == sceneOf(first));
        CHECK(waitFor([&] { return wes.takeScene(frame, got) && frame > first + 20u; }, 5000));
        CHECK(got == sceneOf(frame));
        // packed against the frame before, far under the 70 KB each opens to (and the first alone, about 70 KB)
        CHECK(waitFor([&] { return wes.sceneStats().frames >= 20u; }, 10000));
        const MatchClient::SceneStats st = wes.sceneStats();
        CHECK(st.wireBytes * 4u < st.frames * 70000u && st.refused == 0u);
        CHECK(wes.newestFrame() == startFrames && startFrames < 16u && wes.status() == MatchClient::Status::Running);   // 16: past any delay
        CHECK(!ana->failed && !copy->failed);
    }

    // a watcher that did not ask to only draw, one whose build is older than the thin stream, and any watcher of a server without
    // --thin-stream get no drawing: they run the fight
    TEST(thin_stream_goes_only_to_spectators_that_asked_and_know_it)
    {
        {
            CopyStarts starts;
            ServerConfig cfg = thinConfig(starts);
            RunningServer rs(cfg);
            LineSocket a, w, o;
            std::map<std::string, std::string> fight;
            auto ana = startWorldFight(cfg, a, fight);
            auto copy = playCopy(starts.wait());
            SceneSender sender(*copy);
            CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
            CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
            auto wes = playWatcher(cfg, w);
            CHECK(!watchThin(cfg, o, "Old", p::kWireThin - 1).count("thin"));
            CHECK(waitFor([&] { return wes->frame > 60; }, 15000));
            uint32_t f = 0;
            std::vector<uint8_t> got;
            CHECK(!wes->client.takeScene(f, got));
            CHECK(!ana->failed && !wes->failed && !copy->failed);
        }
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(!starts.wait().count("WOTM_THIN_STREAM"));
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        CHECK(!watchThin(cfg, w, "Wes").count("thin"));
    }

    // a server that shows its spectators the past (--spectate-delay, against ghosting) sends no live drawing: a thin spectator there
    // before the fight starts watches it as a plain one, from the delayed inputs
    TEST(thin_stream_is_off_with_a_spectate_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        cfg.spectateDelayMs = 2000;
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        LineSocket a, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto match = watchThin(cfg, w, "Wes");   // its MATCH comes with the fight's start
        CHECK(match.count("watch") && !match.count("thin"));
        const auto env = starts.wait();
        CHECK(!env.empty() && !env.count("WOTM_THIN_STREAM"));   // nobody to draw for: the copy records nothing
    }

    // the test copy's drawing of `bytes` bytes a frame, sent every `everyMs`
    struct BigSceneSender
    {
        std::atomic<bool> stop{false};
        std::thread thread;
        BigSceneSender(WorldMember &copy, size_t bytes, int everyMs)
        {
            thread = std::thread([this, &copy, bytes, everyMs] {
                while (!stop)
                {
                    const uint32_t f = copy.frame;
                    copy.client.sendScene(f, drawingOf(f, bytes));
                    std::this_thread::sleep_for(std::chrono::milliseconds(everyMs));
                }
            });
        }
        ~BigSceneSender()
        {
            stop = true;
            thread.join();
        }
    };

    // the test copy as the game's draws for thin spectators: seat 0's frame always, and one for every seat the server says is followed
    std::vector<uint8_t> sceneOf(uint32_t f, uint8_t seat) { return drawingOf(f * 8u + seat, 70000); }
    struct SeatSceneSender
    {
        std::atomic<bool> stop{false};
        std::atomic<uint32_t> draws{0xFFFFFFFFu};   // the seats this copy can draw (the game's copy draws a seat only from a view it has)
        std::thread thread;
        explicit SeatSceneSender(WorldMember &copy)
        {
            thread = std::thread([this, &copy] {
                while (!stop)
                {
                    const uint32_t f = copy.frame;
                    const uint32_t seats = (copy.client.sceneSeats() & draws) | 1u;
                    for (uint8_t seat = 0; seat < p::kMaxPlayers; ++seat)
                        if (seats & (1u << seat))
                            copy.client.sendScene(f, sceneOf(f, seat), seat);
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
            });
        }
        ~SeatSceneSender()
        {
            stop = true;
            thread.join();
        }
    };

    // a thin spectator gets the frames of the seat it follows (SceneSeat): seat 0's until it says another, then that seat's once its
    // copy draws it (the server tells the copy every seat followed: SceneSeats), and seat 0's again when it goes back
    TEST(thin_spectator_gets_the_frames_of_the_seat_it_follows)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        SeatSceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        const auto match = watchThin(cfg, w, "Wes");
        CHECK(match.count("thin"));
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(wes.start(c, err) && waitStartedRunning(wes, 5000));
        uint32_t frame = 0;
        std::vector<uint8_t> got;
        uint8_t seatGot = 0xFF;   // the seat the frame says it is drawn for
        auto shows = [&](uint8_t seat) {
            return waitFor([&] { return wes.takeScene(frame, got, &seatGot) && got == sceneOf(frame, seat) && seatGot == seat; }, 5000);
        };
        CHECK(shows(0));
        wes.sendSceneSeat(2);
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x4u; }, 5000));
        CHECK(shows(2));
        wes.sendSceneSeat(0);
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x1u; }, 5000));
        CHECK(shows(0));
        CHECK(wes.sceneStats().refused == 0u && !ana->failed && !copy->failed);
    }

    // in a parked fight a thin spectator never follows a parked seat (the copy would draw the far point): one it asks for is refused and it
    // keeps its own, and when the seat it follows parks (its holder leaves) it follows the first seat a player holds
    TEST(thin_spectator_never_follows_a_parked_seat)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        cfg.worldBots = false;
        cfg.worldParkSeats = true;
        cfg.serverClock = true;
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        auto copy = playCopy(starts.wait());
        SeatSceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30 && bia->frame > 30; }, 10000));
        LineSocket w;
        const auto match = watchThin(cfg, w, "Wes");
        CHECK(match.count("thin"));
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(wes.start(c, err) && waitStartedRunning(wes, 5000));
        const uint32_t bias = 1u << static_cast<uint32_t>(bia->client.localPlayer());
        wes.sendSceneSeat(5);   // nobody holds seat 6: parked
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        CHECK(copy->client.sceneSeats() == 0x1u);
        wes.sendSceneSeat(static_cast<uint8_t>(bia->client.localPlayer()));
        CHECK(waitFor([&] { return copy->client.sceneSeats() == bias; }, 5000));
        bia->halt();
        bia->client.stop();
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x1u; }, 8000));   // back on Ana's seat
        CHECK(!ana->failed && !copy->failed);
    }

    // two thin spectators on different seats each get their own seat's frames, and the copy is told both; a seat the copy stops drawing
    // (its last frame going stale) gives seat 0's frames again; a spectator that leaves takes its seat out of what the copy is told
    TEST(thin_spectators_on_different_seats_each_get_their_own)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        SeatSceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        MatchClient wes, xia;
        std::string err;
        for (auto [w, c, name] : {std::tuple{&w1, &wes, "Wes"}, std::tuple{&w2, &xia, "Xia"}})
        {
            const auto match = watchThin(cfg, *w, name);
            CHECK(match.count("thin"));
            ClientConfig cc = joinerConfig(cfg, match);
            cc.watch = true;
            CHECK(c->start(cc, err) && waitStartedRunning(*c, 5000));
        }
        uint32_t frame = 0;
        std::vector<uint8_t> got;
        auto shows = [&](MatchClient &c, uint8_t seat) {
            return waitFor([&] { return c.takeScene(frame, got) && got == sceneOf(frame, seat); }, 5000);
        };
        sender.draws = 0x7;   // seat 3 not yet: its spectator gets seat 0's
        wes.sendSceneSeat(2), xia.sendSceneSeat(3);
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0xCu; }, 5000));
        CHECK(shows(wes, 2) && shows(xia, 0));
        sender.draws = 0xF;
        CHECK(shows(xia, 3));
        sender.draws = 0x7;   // the copy stops drawing seat 3: its last frame goes stale
        CHECK(shows(xia, 0) && shows(wes, 2));
        xia.stop();
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x4u; }, 5000));
        CHECK(shows(wes, 2) && wes.sceneStats().refused == 0u && !ana->failed && !copy->failed);
    }

    // in a 16-seat world a thin spectator follows a seat past 8: the copy is told the whole mask (SceneSeats past kSceneSeatsByte) and
    // the spectator gets that seat's frames; back on a seat of the first 8, the mask goes back to its one byte
    TEST(thin_spectator_follows_a_seat_past_eight)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        cfg.maxPlayers = 16, cfg.worldBuild = "b1";   // (sixteenSeatWorld's)
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        SeatSceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        const auto match = watchThin(cfg, w, "Wes");
        CHECK(match.count("thin"));
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(wes.start(c, err) && waitStartedRunning(wes, 5000));
        uint32_t frame = 0;
        std::vector<uint8_t> got;
        uint8_t seatGot = 0xFF;
        auto shows = [&](uint8_t seat) {
            return waitFor([&] { return wes.takeScene(frame, got, &seatGot) && got == sceneOf(frame, seat) && seatGot == seat; }, 5000);
        };
        CHECK(shows(0));
        wes.sendSceneSeat(12);
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x1000u; }, 5000));
        CHECK(shows(12));
        wes.sendSceneSeat(16);   // no such seat in a 16-seat fight: it keeps seat 12
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(copy->client.sceneSeats() == 0x1000u && shows(12));
        wes.sendSceneSeat(3);
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x8u; }, 5000));
        CHECK(shows(3));
        CHECK(wes.sceneStats().refused == 0u && !ana->failed && !copy->failed);
    }

    // a copy below kWireWideSeats (it says no wire level) reads SceneSeats' first byte only: told the seats of the first 8 alone, it keeps
    // drawing the seats 2 to 8 thin clients follow while one follows a seat past 8, which it cannot draw
    TEST(thin_copy_below_wire_eleven_is_told_the_first_eight_seats)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        cfg.maxPlayers = 16, cfg.worldBuild = "b1";
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait(), 0, "cfg", std::chrono::milliseconds(5), p::kWireWideSeats - 1);
        SeatSceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        MatchClient wes, xia;
        std::string err;
        for (auto [w, c, name] : {std::tuple{&w1, &wes, "Wes"}, std::tuple{&w2, &xia, "Xia"}})
        {
            const auto match = watchThin(cfg, *w, name);
            ClientConfig cc = joinerConfig(cfg, match);
            cc.watch = true;
            CHECK(c->start(cc, err) && waitStartedRunning(*c, 5000));
        }
        wes.sendSceneSeat(2), xia.sendSceneSeat(12);
        CHECK(waitFor([&] { return copy->client.sceneSeats() == 0x4u; }, 5000));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(copy->client.sceneSeats() == 0x4u && !ana->failed && !copy->failed);
    }

    // where a thin joiner's inputs start (its ThinStart), read once it has come: the server sends it right after the Start that
    // waitStartedRunning sees, so a read at once may still find the match's start (its delay, 15 frames at most; these joiners come
    // into fights past frame 100). The client keeps no copy of the ThinStart frame, so this is its first missing frame, read once, the
    // first time it is past the match's start: the ThinStart frame, or a frame or two after it when sealed inputs already came (they
    // come at the seal's pace, and it is polled every 5 ms). It can be later than the ThinStart, never earlier. A ThinStart that never
    // comes fails a check (and gives 0)
    uint32_t thinStartOf(MatchClient &c)
    {
        uint32_t seen = 0;
        const bool came = waitFor([&] { return (seen = c.firstMissing()) > 30u; }, 5000);
        CHECK(came);
        return came ? seen : 0u;
    }

    // a thin player (docs/ONLINE.md "Thin players"): a member that runs no game. It takes a pad sample whenever one is due
    // (MatchClient::sampleDue), sends them as proposals and never a hash; a joiner says it is ready until its takeover. `stallMs`: once, at
    // frame `stallAt`, it takes nothing for that long (a page busy loading); `lead` is the most its proposals ran past the sealed frames
    // after that, and `delay` its delay then
    struct ThinPlayer
    {
        MatchClient client;
        std::atomic<bool> stop{false};
        std::atomic<uint32_t> frame{0}, lead{0}, delay{0};
        std::atomic<uint32_t> stallAt{MatchClient::kNoFrame};   // the thread sets it back to kNoFrame once it stalled
        int stallMs = 0;
        std::thread thread;
        void play(uint32_t first)
        {
            frame = first;
            thread = std::thread([this, first] {
                uint32_t readyAt = MatchClient::kNoFrame;
                while (!stop)
                {
                    if (client.takeoverFrame() == MatchClient::kNoFrame && client.firstMissing() / 15u != readyAt)
                        client.ready(client.firstMissing()), readyAt = client.firstMissing() / 15u;
                    if (frame >= stallAt)   // (reached or passed: a stall set for a frame already gone still happens, once)
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(stallMs));
                        stallAt = MatchClient::kNoFrame;
                    }
                    if (!client.sampleDue())
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        continue;
                    }
                    const uint32_t at = client.pushSample(pressed(static_cast<uint16_t>(frame.load() & 0xFF)));
                    if (at != MatchClient::kNoFrame && stallAt == MatchClient::kNoFrame && frame > first + 60u)
                        lead = std::max(lead.load(), at - std::min(at, client.firstMissing())), delay = client.delay();
                    ++frame;
                }
            });
        }
        ~ThinPlayer()
        {
            stop = true;
            if (thread.joinable())
                thread.join();
        }
    };

    ServerConfig thinPlayerConfig(CopyStarts &starts)
    {
        ServerConfig c = clockConfig(starts);
        c.thinStream = true;
        return c;
    }

    // a client that only draws (HELLO thin=1) joining a world fight on the server clock holds a seat (MATCH thin=1): its samples drive its
    // seat every frame, the copy runs them, it gets the copy's frames of its own seat, and the fight goes on without its hashes
    TEST(thin_player_holds_a_seat_and_its_samples_drive_it)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, t;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        Member am, tm;   // both clients connect before either waits for the start (it waits for every member)
        am.match = worldMatch(a);
        tm.match = worldMatch(t);
        CHECK(!am.match.count("thin") && am.match.count("clock") && am.match.at("clock") == "1");
        CHECK(tm.match.count("thin") && tm.match.at("thin") == "1" && !tm.match.count("join"));
        auto ana = std::make_unique<WorldMember>();
        ThinPlayer tia;
        ClientConfig ac = clientFor(cfg.port, am), tc = clientFor(cfg.port, tm);
        ac.bots = p::seatList(am.match.at("bots"), 8), tc.bots = p::seatList(tm.match.at("bots"), 8);
        std::string err;
        CHECK(ana->client.start(ac, err) && tia.client.start(tc, err));
        CHECK(waitStartedRunning(ana->client, 5000) && waitStartedRunning(tia.client, 5000));
        ana->play();
        tia.play(0);
        auto copy = playCopy(starts.wait());
        SeatSceneSender sender(*copy);
        const int seat = tia.client.localPlayer();
        CHECK(seat >= 0 && seat != ana->client.localPlayer());
        CHECK(waitFor([&] { return copy->frame > 90; }, 15000));
        const uint32_t from = copy->frame - 40;
        int repeats = 0, bots = 0;   // a new pattern every frame: a frame that repeats the one before had no sample of hers
        for (uint32_t f = from; f < from + 30; ++f)
        {
            const PadState in = copy->inputsOf(f).at(static_cast<size_t>(seat));
            repeats += in == copy->inputsOf(f - 1).at(static_cast<size_t>(seat)) ? 1 : 0;
            bots += in.bot() ? 1 : 0;
        }
        CHECK(repeats <= 1 && bots == 0);
        uint32_t frame = 0;
        uint8_t drawn = 0xFF;
        std::vector<uint8_t> got;
        CHECK(waitFor([&] { return tia.client.takeScene(frame, got, &drawn) && drawn == seat && got == sceneOf(frame, static_cast<uint8_t>(seat)); }, 5000));
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // ---- a big-map world whose players all draw the server's copy (thin): monsters past 16 (--world-bigmap-monsters;
    // docs/investigacoes/2026-12-16/supermap-30, H1) ----

    // a world on the big-map city 9 whose fights hold `monsters` when every player in them is thin (0: the setting off)
    ServerConfig past16Config(CopyStarts &starts, int monsters)
    {
        ServerConfig c = thinPlayerConfig(starts);
        c.bigMapStages = "9";
        c.worldBuild = "b1";
        c.worldBigMapMonsters = monsters;
        return c;
    }

    // how many monsters of each species a MATCH's monsters list has (costumes aside: "3:1" is a 3)
    std::map<int, int> speciesCounts(const std::vector<std::string> &monsters)
    {
        std::map<int, int> out;
        for (const std::string &m : monsters)
            ++out[std::atoi(m.c_str())];
        return out;
    }

    // with --world-bigmap-monsters 30, a fight on a big-map city whose players are all thin holds 30 monsters: the seats, then the
    // game's own AIs past slot 16, no species more than 4 times. The players' MATCH and the copy's WOTM_MATCH list the same 30 (one
    // configuration hash), MATCH says past16=1 for the players' games to form the fight, and the copy runs with WOTM_PAST16=1
    TEST(bigmap_world_of_thin_players_fights_past_16_monsters)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1 ram=128") == "JOINED WRLD");
        const auto match = worldMatch(t);
        CHECK(match.count("bigmap") && match.count("thin") && match.count("past16") && match.at("past16") == "1");
        const std::vector<std::string> monsters = splitList(match.at("monsters"));
        CHECK(monsters.size() == 30u && match.at("players") == std::to_string(cfg.maxPlayers));
        CHECK(monsters.front() == "2");
        for (const auto &[species, n] : speciesCounts(monsters))
            CHECK(species >= 1 && n <= wotm_monsters::kMaxOfOne);
        const auto env = starts.wait();
        CHECK(env.count("WOTM_PAST16") && env.at("WOTM_PAST16") == "1");
        CHECK(env.at("WOTM_MATCH") == match.at("monsters") + "," + match.at("stage"));
    }

    // a 128 MB and a 64 MB fighter in one fight on a big-map city: the fight plays the stock version for both, and its copy too (no
    // WOTM_BIGMAP): one version for the whole fight
    TEST(bigmap_world_fight_with_a_64_mb_fighter_plays_the_stock_version_everywhere)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        LineSocket big, small;
        CHECK(joinWorld(big, cfg.port, "Ana", 3, "b1", "thin=1 ram=128") == "JOINED WRLD");
        CHECK(joinWorld(small, cfg.port, "Bia", 4) == "JOINED WRLD");
        const Due due = worldMatchDue(cfg);
        const auto bm = worldMatch(big, due), sm = worldMatch(small, due);
        CHECK(bm.at("stage") == "1" && sm.at("stage") == "1" && !bm.count("bigmap") && !sm.count("bigmap"));
        CHECK(!starts.wait().count("WOTM_BIGMAP"));
    }

    // a fight on a big-map city that plays its stock version (a 64 MB fighter in it) takes a 64 MB joiner and a 64 MB watcher mid-fight:
    // they load the stock version, as the fight does (no bigmap=1 in their MATCH)
    TEST(bigmap_world_stock_fight_takes_64_mb_joiners_and_watchers)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");   // 64 MB: its fight plays the stock version
        const auto fight = worldMatch(a);
        CHECK(fight.at("stage") == "1" && !fight.count("bigmap"));
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");   // a 64 MB joiner drops in
        const auto joined = worldMatch(b);
        CHECK(joined.at("stage") == "1" && !joined.count("bigmap") && joined.count("join"));
        LineSocket w;
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "") == "JOINED WRLD");   // a 64 MB watcher too, on the stock version
        const auto watched = worldMatch(w);
        CHECK(watched.at("stage") == "1" && !watched.count("bigmap") && watched.count("watch"));
    }

    // the copy plays the version the players' MATCH names: WOTM_BIGMAP=1 when it says bigmap=1 (the same configuration hash), and no
    // WOTM_BIGMAP on a stock city's fight
    TEST(bigmap_copy_plays_the_version_the_match_names)
    {
        const auto fight = [](const std::string &bigMaps) {
            CopyStarts starts;
            ServerConfig cfg = past16Config(starts, 0);
            cfg.bigMapStages = bigMaps;
            RunningServer rs(cfg);
            LineSocket t;
            CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1 ram=128") == "JOINED WRLD");
            const auto match = worldMatch(t);
            const auto env = starts.wait();
            CHECK(match.count("bigmap") == env.count("WOTM_BIGMAP"));
            return env.count("WOTM_BIGMAP") ? env.at("WOTM_BIGMAP") : std::string();
        };
        CHECK(fight("9") == "1");   // the world's city 9 is a big map
        CHECK(fight("4").empty());  // 9 is not
    }

    // off by default, off a big-map city, and in a fight with a player whose game runs it (it could not hold past 16): the fight has
    // its seats' monsters and no past16, and the copy no WOTM_PAST16
    TEST(bigmap_world_past_16_only_on_a_big_map_with_every_player_thin)
    {
        const auto plain = [](int monsters, const std::string &bigMaps, const std::string &anaHello) {
            CopyStarts starts;
            ServerConfig cfg = past16Config(starts, monsters);
            cfg.bigMapStages = bigMaps;
            RunningServer rs(cfg);
            LineSocket a, t;
            CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", anaHello) == "JOINED WRLD");
            CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1 ram=128") == "JOINED WRLD");
            const Due due = worldMatchDue(cfg);
            const auto am = worldMatch(a, due), tm = worldMatch(t, due);
            CHECK(!am.count("past16") && !tm.count("past16"));
            CHECK(splitList(tm.at("monsters")).size() == static_cast<size_t>(cfg.maxPlayers));
            CHECK(!starts.wait().count("WOTM_PAST16"));
        };
        plain(0, "9", "thin=1 ram=128");   // the setting off
        plain(30, "4", "thin=1 ram=128");  // city 9 is no big map
        plain(30, "9", "ram=128");         // Ana's game runs the fight
    }

    // once a fight holds past 16, a player or a spectator whose game would run it is refused (it cannot hold the monsters); one that
    // only draws takes a seat or watches, its MATCH with past16=1
    TEST(bigmap_world_past_16_fight_takes_only_players_and_spectators_that_draw)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1 ram=128") == "JOINED WRLD");
        CHECK(worldMatch(t).at("past16") == "1");
        LineSocket b;
        const std::string refused = joinWorld(b, cfg.port, "Bia", 4, "b1", "ram=128");
        CHECK(refused.rfind("ERROR past16 ", 0) == 0);
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 5, "b1", "thin=1 ram=128") == "JOINED WRLD");
        const auto cm = p::keyValues(p::words(readUntil(c, "MATCH")));
        CHECK(cm.count("join") && cm.count("thin") && cm.count("past16") && cm.at("past16") == "1");
        LineSocket w;
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "").rfind("ERROR watch-unsupported ", 0) == 0);
        LineSocket v;
        hello(v, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " thin=1 ram=128");
        v.sendLine("WATCH WRLD Val");
        const auto vm = p::keyValues(p::words(readUntil(v, "MATCH")));
        CHECK(vm.count("watch") && vm.count("thin") && vm.count("past16") && vm.at("past16") == "1");
    }

    // a member of the world whose client says wire level `wire`, with `extra` in its HELLO: the line its JOIN gets
    std::string joinWorldAt(LineSocket &s, uint16_t port, const std::string &name, int monster, int wire, const std::string &extra)
    {
        hello(s, port, "b1", "wire=" + std::to_string(wire) + " " + extra);
        s.sendLine("JOIN WRLD " + name + " " + std::to_string(monster));
        return readUntil(s, "");
    }

    // a fight past 16 monsters needs every game in it to form it on the past-16 tables, which only a client at kWirePast16 knows to do
    // (MATCH past16=1). A member below it keeps the fight at its seats' monsters; it joins a big-map world, and a stock one, as before
    TEST(bigmap_world_past_16_needs_every_member_to_know_it)
    {
        const auto fight = [](int anaWire, int tiaWire, const std::string &bigMaps) {
            CopyStarts starts;
            ServerConfig cfg = past16Config(starts, 30);
            cfg.bigMapStages = bigMaps;
            RunningServer rs(cfg);
            LineSocket a, t;
            CHECK(joinWorldAt(a, cfg.port, "Ana", 3, anaWire, "thin=1 ram=128") == "JOINED WRLD");
            CHECK(joinWorldAt(t, cfg.port, "Tia", 2, tiaWire, "thin=1 ram=128") == "JOINED WRLD");
            const Due due = worldMatchDue(cfg);
            const auto am = worldMatch(a, due), tm = worldMatch(t, due);
            CHECK(am.count("thin") && tm.count("thin"));
            return std::make_pair(am.count("past16") + tm.count("past16"), splitList(tm.at("monsters")).size());
        };
        CHECK(fight(p::kWirePast16, p::kWirePast16, "9") == std::make_pair(size_t{2}, size_t{30}));
        CHECK(fight(p::kWirePast16 - 1, p::kWirePast16, "9") == std::make_pair(size_t{0}, size_t{8}));      // Ana's page knows 16 at most
        CHECK(fight(p::kWirePast16 - 1, p::kWirePast16 - 1, "4") == std::make_pair(size_t{0}, size_t{8}));  // a stock city: as before
    }

    // the watchers waiting in the lobby at the start count as the members do: one whose game would run the fight (a full spectator) or
    // whose client does not know past16 keeps it at its seats' monsters, and watches it; a thin one at kWirePast16 watches it past 16
    TEST(bigmap_world_past_16_counts_the_watchers_waiting_for_the_start)
    {
        const auto fight = [](const std::string &wesHello) {
            CopyStarts starts;
            ServerConfig cfg = past16Config(starts, 30);
            cfg.worldStartWaitMs = 1500;
            RunningServer rs(cfg);
            LineSocket w;
            hello(w, cfg.port, "b1", wesHello);
            w.sendLine("WATCH WRLD Wes");
            CHECK(readUntil(w, "") == "JOINED WRLD");
            LineSocket t;
            CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWirePast16, "thin=1 ram=128") == "JOINED WRLD");
            const auto tm = worldMatch(t);
            const auto wm = p::keyValues(p::words(readUntil(w, "MATCH")));
            CHECK(wm.count("watch"));
            return tm.count("past16") + wm.count("past16");
        };
        CHECK(fight("wire=" + std::to_string(p::kWirePast16) + " thin=1 ram=128") == 2u);
        CHECK(fight("wire=" + std::to_string(p::kWirePast16) + " ram=128") == 0u);               // its game would run the fight
        CHECK(fight("wire=" + std::to_string(p::kWirePast16 - 1) + " thin=1 ram=128") == 0u);   // its client knows 16 at most
    }

    // a stream-first client (HELLO promote=1) stays on the stream on a big map, so it draws: past 16 takes it at the start and mid-fight
    TEST(bigmap_world_past_16_takes_a_stream_first_client)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorldAt(a, cfg.port, "Ana", 3, p::kWirePast16, "promote=1 ram=128") == "JOINED WRLD");
        const auto am = worldMatch(a);
        CHECK(am.count("thin") && !am.count("promote") && am.count("past16"));
        LineSocket b;
        CHECK(joinWorldAt(b, cfg.port, "Bo", 4, p::kWirePast16, "promote=1 ram=128") == "JOINED WRLD");
        const auto bm = p::keyValues(p::words(readUntil(b, "MATCH")));
        CHECK(bm.count("join") && bm.count("thin") && !bm.count("promote") && bm.count("past16"));
    }

    // mid-fight, a joiner or spectator whose client does not know past16 is refused, even one that draws; a client that draws and knows
    // it, but finds no copy drawing the fight, is told so, not to join as a thin player
    TEST(bigmap_world_past_16_mid_fight_refusals_say_why)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWirePast16, "thin=1 ram=128") == "JOINED WRLD");
        CHECK(worldMatch(t).count("past16"));
        LineSocket old;   // a page that draws but does not know past16: reloading gets it the level, joining as thin would not
        const std::string oldWhy = joinWorldAt(old, cfg.port, "Old", 4, p::kWirePast16 - 1, "thin=1 ram=128");
        CHECK(oldWhy.rfind("ERROR past16 ", 0) == 0 && oldWhy.find("reload") != std::string::npos && oldWhy.find("thin player") == std::string::npos);
        LineSocket w;
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWirePast16 - 1) + " thin=1 ram=128");
        w.sendLine("WATCH WRLD Wes");
        const std::string wesWhy = readUntil(w, "");
        CHECK(wesWhy.rfind("ERROR watch-unsupported ", 0) == 0 && wesWhy.find("reload") != std::string::npos &&
              wesWhy.find("thin spectator") == std::string::npos);

        CopyStarts gone;   // with --copy-restart, between a copy leaving and the next one drawing, the thin seats wait and nobody draws
        ServerConfig gc = past16Config(gone, 30);
        gc.copyRestart = true;
        gc.copyLostMs = 20000;
        gc.port = freePort();
        RunningServer rg(gc);
        LineSocket n;
        CHECK(joinWorldAt(n, gc.port, "Ana", 3, p::kWirePast16, "thin=1 ram=128") == "JOINED WRLD");
        Member nm;
        nm.match = worldMatch(n);
        CHECK(nm.match.count("past16"));
        ThinPlayer ana;   // her game draws the fight: its match connection, so the fight starts
        ClientConfig ac = clientFor(gc.port, nm);
        ac.bots = p::seatList(nm.match.at("bots"), 8);
        std::string err;
        CHECK(ana.client.start(ac, err));
        auto copy = playCopy(gone.wait());
        CHECK(waitStartedRunning(ana.client, 5000));
        ana.play(0);
        CHECK(waitFor([&] { return copy->frame > 30; }, 10000));
        copy->client.stop();
        CHECK(gone.wait(2).size() > 0u);   // the next copy starts, and never comes
        LineSocket late;
        const std::string why = joinWorldAt(late, gc.port, "Cy", 5, p::kWirePast16, "thin=1 ram=128");
        CHECK(why.rfind("ERROR past16 ", 0) == 0 && why.find("thin player") == std::string::npos && why.find("drawing") != std::string::npos);
        LineSocket lw;   // a thin spectator that knows past16, too
        hello(lw, gc.port, "b1", "wire=" + std::to_string(p::kWire) + " thin=1 ram=128");
        lw.sendLine("WATCH WRLD Lu");
        const std::string luWhy = readUntil(lw, "");
        CHECK(luWhy.rfind("ERROR watch-unsupported ", 0) == 0 && luWhy.find("drawing") != std::string::npos &&
              luWhy.find("thin spectator") == std::string::npos);
    }

    // a fight past 16 whose thin spectator places are all taken tells the next thin spectator it is full, not to watch as a thin one
    TEST(bigmap_world_past_16_full_of_thin_spectators_says_full)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        cfg.thinSpectators = 1;
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWirePast16, "thin=1 ram=128") == "JOINED WRLD");
        CHECK(worldMatch(t).count("past16"));
        LineSocket v;
        hello(v, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " thin=1 ram=128");
        v.sendLine("WATCH WRLD Val");
        CHECK(p::keyValues(p::words(readUntil(v, "MATCH"))).count("past16"));
        LineSocket w;
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " thin=1 ram=128");
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "").rfind("ERROR watch-full ", 0) == 0);
    }

    // a page from another build that asks to watch a fight past 16 is told to reload for the world's build first: that is what it
    // can act on, whatever else it lacks
    TEST(bigmap_world_past_16_watcher_of_another_build_is_told_to_reload)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWirePast16, "thin=1 ram=128") == "JOINED WRLD");
        CHECK(worldMatch(t).count("past16"));
        LineSocket w;
        hello(w, cfg.port, "b0", "wire=" + std::to_string(p::kWirePast16 - 1) + " thin=1 ram=128");
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "").rfind("ERROR build differs ", 0) == 0);
    }

    // --world-bigmap-monsters takes 0 or 17 to 30, and runs only where it can: a world with big-map cities, the thin stream and the
    // server clock. Anything else is refused at the start, not ignored
    TEST(bigmap_world_past_16_setting_is_refused_where_it_cannot_run)
    {
        CHECK(Server::worldBigMapMonstersFor("0") == 0 && Server::worldBigMapMonstersFor("30") == 30 && Server::worldBigMapSeatsFor("24") == 24);
        for (const char *bad : {"-1", "16", "31", "abc", "", "3x", "+17", " 20"})   // not a count of 17 to 30: refused, not read as 0
            CHECK(Server::worldBigMapMonstersFor(bad) < 0 && Server::worldBigMapSeatsFor(bad) < 0);
        const auto starts = [](const std::function<void(ServerConfig &)> &change) {
            CopyStarts cs;
            ServerConfig cfg = past16Config(cs, 30);
            cfg.log = false;
            change(cfg);
            Server s(cfg);
            std::string err;
            return s.start(err) ? std::string() : err;
        };
        CHECK(starts([](ServerConfig &) {}).empty());
        CHECK(starts([](ServerConfig &c) { c.worldBigMapMonsters = Server::worldBigMapMonstersFor("abc"); }).find("17 to 30") != std::string::npos);
        CHECK(starts([](ServerConfig &c) { c.bigMapStages.clear(); }).find("--bigmap-stages") != std::string::npos);
        CHECK(starts([](ServerConfig &c) { c.thinStream = false; }).find("--thin-stream") != std::string::npos);
        CHECK(starts([](ServerConfig &c) { c.serverClock = false; }).find("--server-clock") != std::string::npos);
        CHECK(starts([](ServerConfig &c) { c.worldBigMapSeats = Server::worldBigMapSeatsFor("abc"); }).find("--world-bigmap-seats takes") !=
              std::string::npos);
        CHECK(starts([](ServerConfig &c) { c.worldBigMapSeats = 30, c.worldBigMapMonsters = 24; }).find("at least as many") != std::string::npos);
        CHECK(starts([](ServerConfig &c) { c.worldBigMapSeats = 24; }).empty());   // seats within the monsters: it starts
        CHECK(starts([](ServerConfig &c) { c.world = false; }).find("needs --world (") != std::string::npos);
        // a count set straight in ServerConfig, not through the flag's parse: the same range holds
        for (const int bad : {10, 16, 31, 40})
            CHECK(starts([bad](ServerConfig &c) { c.worldBigMapMonsters = bad, c.worldBigMapSeats = 0; }).find("17 to 30") != std::string::npos);
        for (const int bad : {10, 16, 31})
            CHECK(starts([bad](ServerConfig &c) { c.worldBigMapSeats = bad; }).find("--world-bigmap-seats takes") != std::string::npos);
    }

    // ---- seats 17 to 30 for thin players (--world-bigmap-seats; docs/investigacoes/2026-12-16/supermap-30, H2) ----

    // with --world-bigmap-seats 30, a past-16 fight (H1) whose members all know seats past 16 (kWireSeatsPast16) seats its AIs too: 30
    // seats, every free one a bot a thin joiner can take. The copy plays 30 players (WOTM_PLAYERS) with those bots (WOTM_NETBOTS)
    TEST(bigmap_world_of_thin_players_seats_past_16)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        cfg.worldBigMapSeats = 30;
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWireSeatsPast16, "thin=1 ram=128") == "JOINED WRLD");
        const auto match = worldMatch(t);
        CHECK(match.at("players") == "30" && splitList(match.at("monsters")).size() == 30u && match.at("past16") == "1");
        CHECK(splitList(match.at("names")).size() == 30u && splitList(match.at("bots")).size() == 29u);
        const auto env = starts.wait();
        CHECK(env.at("WOTM_PLAYERS") == "30" && env.at("WOTM_NETBOTS") == match.at("bots"));
    }

    // a world of 2 seats (--players 2) seats past 16 up to the setting, and so do its monsters: their cap is the fight's seats, which
    // hold the game's 4 players, not the world's 2 (that cap would stop at 28)
    TEST(bigmap_world_of_two_seats_seats_past_16_up_to_the_setting)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        cfg.worldBigMapSeats = 30;
        cfg.maxPlayers = 2;
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWireSeatsPast16, "thin=1 ram=128") == "JOINED WRLD");
        const auto tm = worldMatch(t);
        CHECK(tm.count("past16") && tm.at("players") == "30" && splitList(tm.at("monsters")).size() == 30u);
    }

    // a member whose client does not know seats past 16, off by default, and without H1's monsters past 16: the seats stay the world's
    TEST(bigmap_world_seats_past_16_only_when_every_member_knows_them)
    {
        const auto seats = [](int bigSeats, int bigMonsters, int wire) {
            CopyStarts starts;
            ServerConfig cfg = past16Config(starts, bigMonsters);
            cfg.worldBigMapSeats = bigSeats;
            RunningServer rs(cfg);
            LineSocket t;
            CHECK(joinWorldAt(t, cfg.port, "Tia", 2, wire, "thin=1 ram=128") == "JOINED WRLD");
            return std::atoi(worldMatch(t).at("players").c_str());
        };
        CHECK(seats(30, 30, p::kWireSeatsPast16) == 30);
        CHECK(seats(30, 30, p::kWireSeatsPast16 - 1) == ServerConfig{}.maxPlayers);   // Tia's build knows 16 seats
        CHECK(seats(0, 30, p::kWireSeatsPast16) == ServerConfig{}.maxPlayers);        // the setting off
        CHECK(seats(24, 30, p::kWireSeatsPast16) == 24);
        const auto watched = [](int watcherWire) {   // with a thin watcher waiting for the start at `watcherWire`
            CopyStarts starts;
            ServerConfig cfg = past16Config(starts, 30);
            cfg.worldBigMapSeats = 30;
            cfg.worldStartWaitMs = 1500;
            RunningServer rs(cfg);
            LineSocket w;
            hello(w, cfg.port, "b1", "wire=" + std::to_string(watcherWire) + " thin=1 ram=128");
            w.sendLine("WATCH WRLD Wes");
            CHECK(readUntil(w, "") == "JOINED WRLD");
            LineSocket t;
            CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWireSeatsPast16, "thin=1 ram=128") == "JOINED WRLD");
            return std::atoi(worldMatch(t).at("players").c_str());
        };
        CHECK(watched(p::kWireSeatsPast16) == 30);
        CHECK(watched(p::kWireSeatsPast16 - 1) == ServerConfig{}.maxPlayers);   // the watcher's build knows 16 seats
    }

    // once a fight seats past 16, a joiner or spectator whose client does not know seats past 16 is refused (its game holds 16 seats),
    // even one that only draws; one that knows them takes a bot's seat or watches
    TEST(bigmap_world_seats_past_16_take_only_clients_that_know_them)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        cfg.worldBigMapSeats = 30;
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorldAt(t, cfg.port, "Tia", 2, p::kWireSeatsPast16, "thin=1 ram=128") == "JOINED WRLD");
        CHECK(worldMatch(t).at("players") == "30");
        LineSocket old;
        CHECK(joinWorldAt(old, cfg.port, "Old", 4, p::kWireSeatsPast16 - 1, "thin=1 ram=128").rfind("ERROR past16 ", 0) == 0);
        LineSocket c;
        CHECK(joinWorldAt(c, cfg.port, "Cy", 5, p::kWireSeatsPast16, "thin=1 ram=128") == "JOINED WRLD");
        const auto cm = p::keyValues(p::words(readUntil(c, "MATCH")));
        CHECK(cm.count("join") && cm.count("thin") && cm.at("players") == "30");
        LineSocket w;
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWireSeatsPast16 - 1) + " thin=1 ram=128");
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "").rfind("ERROR watch-unsupported ", 0) == 0);
        LineSocket v;
        hello(v, cfg.port, "b1", "wire=" + std::to_string(p::kWireSeatsPast16) + " thin=1 ram=128");
        v.sendLine("WATCH WRLD Val");
        CHECK(p::keyValues(p::words(readUntil(v, "MATCH"))).count("thin"));
    }

    // a fight that seats past 16 holds more places than the world's: with every one of the world's places taken, a thin joiner that knows
    // seats past 16 takes a seat past them, and the WORLD line counts the fight's seats; once all of them are held it takes no one
    TEST(bigmap_world_seats_past_16_take_joiners_past_the_world_s_places)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        cfg.worldBigMapSeats = 20;
        cfg.maxPlayers = 16;
        RunningServer rs(cfg);
        const int kSpecies[] = {1, 2, 3, 4, 5, 7, 8, 9, 10};   // the playable monsters
        std::vector<std::unique_ptr<LineSocket>> members;
        for (int i = 0; i < 16; ++i)
        {
            members.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorldAt(*members.back(), cfg.port, "P" + std::to_string(i), kSpecies[i % 9], p::kWireSeatsPast16, "thin=1 ram=128") ==
                  "JOINED WRLD");
        }
        CHECK(worldMatch(*members.front()).at("players") == "20");
        for (int i = 16; i < 20; ++i)
        {
            members.push_back(std::make_unique<LineSocket>());
            CHECK(joinWorldAt(*members.back(), cfg.port, "P" + std::to_string(i), 2, p::kWireSeatsPast16, "thin=1 ram=128") == "JOINED WRLD");
            const auto m = p::keyValues(p::words(readUntil(*members.back(), "MATCH")));
            CHECK(m.count("join") && m.count("thin") && std::atoi(m.at("you").c_str()) == i);   // seat i + 1, past 16
        }
        LineSocket late;   // every seat held (the joiners' reserved ones hold their places): the world is full, counted against the fight's seats
        const std::string why = joinWorldAt(late, cfg.port, "Late", 2, p::kWireSeatsPast16, "thin=1 ram=128");
        CHECK(why.rfind("ERROR world-full ", 0) == 0 && why.find(" 20 places") != std::string::npos);
        CHECK(readUntil(*members.front(), "WORLD").find(" fighting seats=16/20") != std::string::npos);
    }

    // the load tool refuses what cannot run: more than 8 bots in a lobby, and a drop-in without --thin (only a thin bot says it is ready)
    TEST(load_options_refuse_a_drop_in_without_thin_and_a_crowded_lobby)
    {
        wotm_net::load::Options o;
        CHECK(wotm_net::load::optionsError(o).empty());
        o.bots = 9;
        CHECK(wotm_net::load::optionsError(o).find("--world") != std::string::npos);
        o.world = true;
        CHECK(wotm_net::load::optionsError(o).empty());
        o.dropIn = true;
        CHECK(wotm_net::load::optionsError(o).find("--thin") != std::string::npos);
        o.thin = true;
        CHECK(wotm_net::load::optionsError(o).empty());
    }

    // thin load bots (wotm_net_load --thin --ram 128) fill a big-map world past 16: 16 start the fight, which seats 30
    // (--world-bigmap-seats), and a second run with --drop-in takes seats past 16 in the fight in progress, each saying it is ready
    // until its takeover; the copy is told to draw those seats for them
    TEST(load_thin_bots_fill_a_big_map_world_past_16_seats)
    {
        CopyStarts starts;
        ServerConfig cfg = past16Config(starts, 30);
        cfg.worldBigMapSeats = 30;
        cfg.maxPlayers = 16;
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        wotm_net::load::Options a;
        a.port = cfg.port, a.world = true, a.thin = true, a.ramMb = 128, a.bots = 16, a.seconds = 12, a.build = "b1", a.prefix = "A";
        wotm_net::load::Result ra, rb;
        std::thread first([&] { ra = wotm_net::load::run(a); });
        const auto env = starts.wait(1, 15000);
        CHECK(env.count("WOTM_PLAYERS") && env.at("WOTM_PLAYERS") == "30");
        auto copy = playCopy(env, 0, "load");
        std::atomic<bool> polling{true};
        std::atomic<uint32_t> followed{0};
        std::thread poll([&] {
            while (polling)
            {
                followed |= copy->client.sceneSeats();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        wotm_net::load::Options b = a;
        CHECK(waitFor([&] { return copy->frame > 30; }, 15000));   // the drop-ins come into a fight in progress
        b.bots = 4, b.seconds = 3, b.dropIn = true, b.prefix = "B";
        rb = wotm_net::load::run(b);
        const bool copyKeptUp = !copy->failed;   // (the fight is still on: the first run plays on, and the copy ends with it)
        first.join();
        polling = false;
        poll.join();
        CHECK(ra.failures.empty() && ra.matchesStarted == 1 && rb.failures.empty() && rb.matchesStarted == 1);
        CHECK(ra.frames > 0u && rb.frames > 0u);   // the bots played: samples went out on the server clock (sampleDue)
        CHECK((followed.load() & 0xFFFF0000u) != 0u);   // a seat past 16 followed: a joiner's
        CHECK(copyKeptUp);
    }

    // a thin player joining a fight in progress takes a bot's seat with no state: the copy is asked for none, and its seat is its own from
    // the takeover the server gives it once it says it is ready
    TEST(thin_player_joins_a_fight_in_progress_without_state)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));   // far enough in that the fight's first frames are not live
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        const auto match = worldMatch(t);
        CHECK(match.count("thin") && match.at("thin") == "1" && match.count("join") && match.at("join") == "1");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
        tia.play(tia.client.firstMissing());
        CHECK(waitFor([&] { return tia.client.firstMissing() + 30u > static_cast<uint32_t>(ana->frame); }, 3000));   // from the live frame (ThinStart)
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        const uint32_t takeover = tia.client.takeoverFrame();
        const size_t seat = static_cast<size_t>(tia.client.localPlayer());
        CHECK(waitFor([&] { return copy->frame > takeover + 20; }, 10000));
        CHECK(copy->inputsOf(takeover - 1).at(seat).bot() && !copy->inputsOf(takeover + 10).at(seat).bot());
        CHECK(copy->answered == 0 && tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // a thin player whose page stalls (it sees the sealed frames late, then all at once) still proposes within its delay of the sealed
    // frames: it takes a sample only when the frame it fills is due, so the frames it missed get their proposals late (merged by the seal)
    // rather than every later one going far ahead (its input landing that much later)
    TEST(thin_player_keeps_its_proposals_within_its_delay)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        const auto match = worldMatch(t);
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
        // the start and the stall from one read: sealed frames arriving in a burst between two reads would put the start past the stall,
        // which would then never come, and the lead would never be measured
        const uint32_t first = tia.client.firstMissing(), stall = first + 5u;
        tia.stallAt = stall, tia.stallMs = 700;   // 21 frames at 30 Hz
        tia.play(first);
        CHECK(waitFor([&] { return tia.lead > 0u && tia.frame > stall + 120u; }, 15000));
        CHECK(tia.lead <= tia.delay + 1u && !ana->failed && !copy->failed);
    }

    // a thin player holding a seat when the copy falls behind (no hash within copyBehindMs, judged inside the hash check) is taken out
    // with it, and the server goes on: the member keeps its fight
    TEST(thin_player_is_taken_out_when_the_copy_falls_behind)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.copyBehindMs = 1500;
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        const auto match = worldMatch(t);
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
        tia.play(tia.client.firstMissing());
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        copy->halt();   // its game stops; its connection stays (no hash of the frames the members hash)
        CHECK(waitFor([&] { return tia.client.status() != MatchClient::Status::Running; }, 15000));
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 60; }, 10000) && !ana->failed);
        LineSocket w;
        hello(w, cfg.port);
        w.sendLine("LIST");
        CHECK(readUntil(w, "LOBBY").rfind("LOBBY WRLD", 0) == 0u);   // the server still answers
    }

    // a thin player takes a seat another thin player held and left: its inputs come from the live frame, not the last holder's, its
    // frames start alone (none packed against the last holder's, here while a spectator keeps that seat drawn), and it keeps the seat
    TEST(thin_player_takes_a_seat_left_by_a_player)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b, t, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        SeatSceneSender sender(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        const auto sceneOfSeat = [](ThinPlayer &tp, int seat) {
            uint32_t frame = 0;
            uint8_t drawn = 0xFF;
            std::vector<uint8_t> got;
            return waitFor([&] { return tp.client.takeScene(frame, got, &drawn) && drawn == seat && got == sceneOf(frame, static_cast<uint8_t>(seat)); },
                           2000);
        };
        CHECK(joinWorld(b, cfg.port, "Bia", 10, "b1", "thin=1") == "JOINED WRLD");
        ThinPlayer bia;
        std::string err;
        CHECK(bia.client.start(joinerConfig(cfg, worldMatch(b)), err) && waitStartedRunning(bia.client, 5000));
        const int seat = bia.client.localPlayer();
        bia.play(bia.client.firstMissing());
        CHECK(waitFor([&] { return bia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        CHECK(sceneOfSeat(bia, seat));
        MatchClient wes;   // follows the seat, so the copy keeps drawing it between its holders
        ClientConfig wc = joinerConfig(cfg, watchThin(cfg, w, "Wes"));
        wc.watch = true;
        CHECK(wes.start(wc, err) && waitStartedRunning(wes, 5000));
        wes.sendSceneSeat(static_cast<uint8_t>(seat));
        CHECK(waitFor([&] { return (copy->client.sceneSeats() >> seat) & 1u; }, 5000));
        bia.stop = true;
        bia.thread.join();
        bia.client.stop();
        CHECK(readUntil(b, "LEFT WRLD").size() > 0u);
        const uint32_t left = static_cast<uint32_t>(ana->frame);
        CHECK(waitFor([&] { return ana->frame > left + 60; }, 10000));
        CHECK(joinWorld(t, cfg.port, "Tia", 10, "b1", "thin=1") == "JOINED WRLD");   // Bia's monster: her seat
        const auto match = worldMatch(t);
        ThinPlayer tia;
        CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
        CHECK(tia.client.localPlayer() == seat);
        tia.play(tia.client.firstMissing());
        CHECK(waitFor([&] { return tia.client.firstMissing() + 30u > static_cast<uint32_t>(ana->frame); }, 3000));
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        CHECK(sceneOfSeat(tia, seat));   // a key frame comes only every kKeyEvery: a frame packed against Bia's last is never unpacked
        const uint32_t takeover = tia.client.takeoverFrame();
        CHECK(waitFor([&] { return copy->frame > takeover + 400u; }, 20000));   // past behind-the-clock's 5 s and grace
        CHECK(!copy->inputsOf(takeover + 380u).at(static_cast<size_t>(seat)).bot() && tia.client.status() == MatchClient::Status::Running);
        CHECK(!ana->failed && !copy->failed);
    }

    // with only a thin player seated (no member's hash to agree with), a joiner that runs the game is checked by the copy's hashes and
    // seated
    TEST(thin_player_alone_lets_a_joiner_be_checked_by_the_copy)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket t, b;
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        Member tm;
        tm.match = worldMatch(t);
        CHECK(tm.match.count("thin"));
        ThinPlayer tia;
        ClientConfig tc = clientFor(cfg.port, tm);
        tc.bots = p::seatList(tm.match.at("bots"), 8);
        std::string err;
        CHECK(tia.client.start(tc, err) && waitStartedRunning(tia.client, 5000));
        tia.play(0);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        CHECK(!bia->failed && !copy->failed && tia.client.status() == MatchClient::Status::Running);
    }

    // a thin player sends no hash (it runs no game): one it sends anyway is dropped. Here the only one seated, with a hash of frame kNoFrame
    // (the same as its hashFrom) and a run of hashes of earlier frames (which a joiner's checks would take): the copy is not judged behind
    // for a frame nobody runs, and the fight goes on
    TEST(thin_player_hash_is_ignored)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.copyBehindMs = 1000;
        RunningServer rs(cfg);
        LineSocket t;
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        Member tm;
        tm.match = worldMatch(t);
        ThinPlayer tia;
        ClientConfig tc = clientFor(cfg.port, tm);
        tc.bots = p::seatList(tm.match.at("bots"), 8);
        std::string err;
        CHECK(tia.client.start(tc, err) && waitStartedRunning(tia.client, 5000));
        tia.play(0);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        tia.client.sendHash(MatchClient::kNoFrame, 0);
        for (uint32_t f = 0; f < 64; f += 8)
            tia.client.sendHash(f, 0x1234u + f);
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        CHECK(copy->client.status() == MatchClient::Status::Running && !copy->failed && tia.client.status() == MatchClient::Status::Running);
    }

    // Repair from the copy (docs/investigacoes/2026-12-07/tier1-rollback/README.md section 9): a fight with the copy as referee where
    // Bia's client can load the copy's state mid-fight (HELLO repair=1)
    struct RepairFight
    {
        CopyStarts starts;
        ServerConfig cfg;
        RunningServer rs{cfg};
        std::vector<std::unique_ptr<LineSocket>> lines;
        std::vector<std::unique_ptr<WorldMember>> members;
        WorldMember *ana = nullptr, *bia = nullptr;
        std::unique_ptr<WorldMember> copy;
        static ServerConfig repairConfig(CopyStarts &s, const std::function<void(ServerConfig &)> &tune)
        {
            ServerConfig c = copyConfig(s);
            c.worldStartWaitMs = 600;
            c.repairLoadMs = 4000;
            if (tune)
                tune(c);
            return c;
        }
        // `tune`: the test's own server settings; `biaClient`: Bia's client settings
        explicit RepairFight(const std::function<void(ServerConfig &)> &tune = {}, const std::function<void(ClientConfig &)> &biaClient = {})
            : cfg(repairConfig(starts, tune))
        {
            members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, [&](size_t i, ClientConfig &c) { if (i == 1 && biaClient) biaClient(c); }, true,
                                        {"", "repair=1"});
            ana = members[0].get(), bia = members[1].get();
            copy = playCopy(starts.wait());
            CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        }
        // a hash frame a few past the copy's: the room has not judged it yet
        uint32_t ahead() const { return (static_cast<uint32_t>(copy->frame) / WorldMember::kHashEvery + 4u) * WorldMember::kHashEvery; }
        // Bia's state goes wrong from a frame the room has not judged, and stays wrong (every hash of hers from there differs) until she
        // loads the copy's: she hears Repair and gets the state, whose frame this returns
        uint32_t stateForBia()
        {
            bia->wrongFrom = ahead();
            CHECK(waitFor([&] { return bia->client.repairAt() != MatchClient::kNoFrame; }, 10000));
            std::vector<uint8_t> state;
            uint32_t from = 0;
            CHECK(waitFor([&] { return bia->client.snapshot(state, from); }, 20000));
            return from;
        }
        // and she keeps running on her diverged state for `onFor` (its hashes past the state's frame too), then loads it (Repaired)
        uint32_t repairBia(std::chrono::milliseconds onFor = std::chrono::milliseconds(1000))
        {
            const uint32_t from = stateForBia();
            std::this_thread::sleep_for(onFor);
            bia->wrongFrom = MatchClient::kNoFrame;
            bia->client.repaired(from);
            return from;
        }
    };

    // a member whose state differs from the copy's, and whose client can take the copy's state mid-fight, is repaired instead of taken
    // out: it hears Repair and gets the copy's state as a joiner; its hashes until it says it loaded the state (Repaired) are not checked
    // (its game runs on its diverged state meanwhile, frames at and past the state's included), and once its hashes match the room's
    // again it plays on
    TEST(copy_repairs_a_member_whose_state_differs)
    {
        RepairFight f;
        f.repairBia();
        const uint32_t after = static_cast<uint32_t>(f.copy->frame);
        CHECK(waitFor([&] { return f.copy->frame > after + 90; }, 10000));   // 3 s on, its hashes checked as a joiner's
        CHECK(f.bia->client.status() == MatchClient::Status::Running && f.copy->answered >= 1 && !f.ana->failed && !f.copy->failed);
    }

    // once the member has loaded the state, a hash of a frame before the state's (its diverged game's, arriving late) is not checked:
    // only one of a frame at or past it counts
    TEST(copy_repair_ignores_hashes_from_before_the_state)
    {
        RepairFight f;
        const uint32_t from = f.repairBia(std::chrono::milliseconds(0));
        const uint32_t before = (from / WorldMember::kHashEvery - 1u) * WorldMember::kHashEvery;
        f.bia->client.sendHash(before, f.copy->hashOf(before) + 1u);   // its diverged game's, late
        const uint32_t after = static_cast<uint32_t>(f.copy->frame);
        CHECK(waitFor([&] { return f.copy->frame > after + 90; }, 10000));
        CHECK(f.bia->client.status() == MatchClient::Status::Running && !f.ana->failed && !f.copy->failed);
    }

    // a member that differs again within a minute of its repair is taken out as before (it votes again once its hashes matched: a hash
    // that differs from the copy's is outvoted): one that keeps diverging has a bug to fix
    TEST(copy_takes_out_a_member_repaired_within_the_minute)
    {
        RepairFight f;
        f.repairBia();
        const uint32_t after = static_cast<uint32_t>(f.copy->frame);
        CHECK(waitFor([&] { return f.copy->frame > after + 90; }, 10000));   // a member again
        f.bia->wrongAt = f.ahead();
        CHECK(waitFor([&] { return f.bia->client.status() == MatchClient::Status::Desynced; }, 10000));
        CHECK(!f.ana->failed && !f.copy->failed);
    }

    // a repaired member that never says it loaded the state is taken out once ServerConfig::repairLoadMs has passed: its hashes are not
    // checked meanwhile, so a client could otherwise dodge the check for good
    TEST(copy_takes_out_a_repaired_member_that_never_loads_the_state)
    {
        RepairFight f;
        f.bia->wrongFrom = f.ahead();
        CHECK(waitFor([&] { return f.bia->client.repairAt() != MatchClient::kNoFrame; }, 10000));
        CHECK(waitFor([&] { return f.bia->client.status() == MatchClient::Status::Desynced; }, 15000));
        CHECK(!f.ana->failed && !f.copy->failed);
    }

    // a repaired member whose client takes the state in no further (it reads its connection no more, so the state never all reaches it)
    // is taken out by the load deadline all the same: the deadline runs from when the server has the whole state to send, so a client
    // can't hold it off. On the server clock (a lockstep fight would freeze on its missing inputs), with a state larger than what a
    // connection takes unacknowledged and the clock's take-out of a member that stops proposing far later, so only the deadline can
    // take it out (before its connection times out)
    TEST(copy_takes_out_a_repaired_member_that_takes_the_state_in_no_further)
    {
        const fs::path dir = tempDir("repairstall");
        RepairFight f([&](ServerConfig &c) { c.diagDir = dir.string(), c.serverClock = true, c.repairLoadMs = 1500, c.clockBehindMs = 60000; },
                      [](ClientConfig &c) { c.stallOnRepair = true; });
        f.copy->state.assign(256u << 10, 0x5A);
        f.bia->wrongFrom = f.ahead();
        CHECK(waitFor([&] { return readDiagDir(dir).find("event=desync_out player=Bia") != std::string::npos; }, 9000));
        CHECK(readDiagDir(dir).find("event=desync_out player=Bia frame=0\n") == std::string::npos);   // the frame of the state it never took
        CHECK(readDiagDir(dir).find("event=repair player=Bia") != std::string::npos && !f.ana->failed && !f.copy->failed);
    }

    // a repaired member that says it loaded the state but sends no hash after is taken out once ServerConfig::repairLoadMs has passed:
    // its hashes must match the room's (checkJoiner) before it is a member again, so it can't play on unchecked
    TEST(copy_takes_out_a_repaired_member_that_sends_no_hash_after_loading)
    {
        RepairFight f;
        const uint32_t from = f.stateForBia();
        f.bia->noHashes = true;
        f.bia->wrongFrom = MatchClient::kNoFrame;
        f.bia->client.repaired(from);
        CHECK(waitFor([&] { return f.bia->client.status() == MatchClient::Status::Desynced; }, 15000));
        CHECK(!f.ana->failed && !f.copy->failed);
    }

    // a Repaired that names a frame other than the state's is not taken: a later one would leave the member's hashes unchecked until
    // that frame, so it is taken out once ServerConfig::repairLoadMs has passed, as one that never says it loaded the state
    TEST(copy_repair_takes_no_load_of_another_frame)
    {
        RepairFight f;
        const uint32_t from = f.stateForBia();
        f.bia->client.repaired(from + 1800u);   // its game still on its diverged state
        CHECK(waitFor([&] { return f.bia->client.status() == MatchClient::Status::Desynced; }, 15000));
        CHECK(!f.ana->failed && !f.copy->failed);
    }

    // the state for a repair asked again of another donor (the copy never sends it): the transfer starts over, and the member being
    // repaired keeps the inputs it runs on (it is no joiner whose inputs start at the state's frame), gets the state and plays on
    TEST(copy_repair_keeps_the_members_inputs_when_the_transfer_starts_over)
    {
        RepairFight f([](ServerConfig &c) { c.snapshotTimeoutMs = 2000; });
        f.copy->answerAsks = false;
        const uint32_t from = f.repairBia(std::chrono::milliseconds(0));
        CHECK(f.ana->answered >= 1);   // the state came from Ana
        const uint32_t after = static_cast<uint32_t>(f.ana->frame);
        CHECK(waitFor([&] { return f.bia->frame > after + 60u; }, 10000) && from != 0u);   // Bia's game ran on all along
        CHECK(f.bia->client.status() == MatchClient::Status::Running && !f.bia->failed && !f.ana->failed);
    }

    // a member whose client cannot take the copy's state mid-fight (no repair=1) is taken out as before
    TEST(copy_takes_out_a_member_that_cannot_be_repaired)
    {
        RepairFight f;
        f.ana->wrongAt = f.ahead();
        CHECK(waitFor([&] { return f.ana->client.status() == MatchClient::Status::Desynced; }, 10000));
        CHECK(f.ana->client.repairAt() == MatchClient::kNoFrame && f.bia->client.status() == MatchClient::Status::Running && !f.copy->failed);
    }

    // a member's hash of a frame far past the frames sealed (Server::kHashAheadMax) is dropped: one of frame kNoFrame from the only
    // member would otherwise hold the judging until the copy is judged behind for it
    TEST(member_hash_far_past_the_sealed_frames_is_ignored)
    {
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.copyBehindMs = 1000;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        ana->client.sendHash(MatchClient::kNoFrame, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        CHECK(copy->client.status() == MatchClient::Status::Running && !copy->failed && !ana->failed);
    }

    // a thin player seated at the fight's start whose copy does not start is taken out before it connects: when it does (the fight goes on
    // for the member that runs the game), it is told so rather than left waiting in a seat that is gone
    TEST(thin_player_taken_out_before_it_connects_is_told)
    {
        CopyStarts starts;
        starts.startable = false;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, t;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        Member am, tm;
        am.match = worldMatch(a);
        tm.match = worldMatch(t);
        CHECK(tm.match.count("thin"));
        auto ana = std::make_unique<WorldMember>();
        ClientConfig ac = clientFor(cfg.port, am), tc = clientFor(cfg.port, tm);
        ac.bots = p::seatList(am.match.at("bots"), 8), tc.bots = p::seatList(tm.match.at("bots"), 8);
        std::string err;
        CHECK(ana->client.start(ac, err));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the copy's start fails meanwhile
        MatchClient tia;
        CHECK(tia.start(tc, err));
        CHECK(waitFor([&] { return tia.status() == MatchClient::Status::Rejected; }, 5000));
        CHECK(tia.message().find("taken out") != std::string::npos);
    }

    // a thin player joining a fight in progress needs no state: a transfer for another joiner that fails (here no donor: the copy never
    // answers and no member runs the game) refuses that joiner and leaves the thin one waiting for its seat
    TEST(thin_joiner_keeps_its_seat_when_a_transfer_fails)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.snapshotTimeoutMs = 500;
        RunningServer rs(cfg);
        LineSocket t, u, b;
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        Member tm;
        tm.match = worldMatch(t);
        ThinPlayer tia;
        ClientConfig tc = clientFor(cfg.port, tm);
        tc.bots = p::seatList(tm.match.at("bots"), 8);
        std::string err;
        CHECK(tia.client.start(tc, err) && waitStartedRunning(tia.client, 5000));
        tia.play(0);
        auto copy = playCopy(starts.wait());
        copy->answerAsks = false;
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        CHECK(joinWorld(u, cfg.port, "Uma", 9, "b1", "thin=1") == "JOINED WRLD");
        const auto umaMatch = worldMatch(u);
        CHECK(umaMatch.count("thin") && umaMatch.count("join"));
        MatchClient uma;   // connected, not ready yet: a joiner with no state
        CHECK(uma.start(joinerConfig(cfg, umaMatch), err) && waitStartedRunning(uma, 5000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.status() == MatchClient::Status::Rejected; }, 15000));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(uma.status() == MatchClient::Status::Running && tia.client.status() == MatchClient::Status::Running);
    }

    // a copy draws every seat of a 16-seat world (its game views and chase cameras); a client below kWireWideSeats only follows seats 1 to
    // 8 (proto::kSceneSeatsByte, the one byte of SceneSeats its copy reads), so past those it is seated as a member that runs the game
    TEST(thin_player_past_the_seats_a_copy_draws_runs_the_game)
    {
        for (const int wire : {p::kWireWideSeats - 1, p::kWireWideSeats})
        {
            CopyStarts starts;
            ServerConfig cfg = thinPlayerConfig(starts);
            cfg.maxPlayers = 16, cfg.worldBuild = "b1";   // (sixteenSeatWorld's)
            cfg.worldStartWaitMs = 4000;
            RunningServer rs(cfg);
            const Due due = worldMatchDue(cfg);
            std::vector<std::unique_ptr<LineSocket>> socks;
            for (int i = 0; i < p::kSceneSeatsByte + 1; ++i)
            {
                socks.push_back(std::make_unique<LineSocket>());
                hello(*socks.back(), cfg.port, "b1", "wire=" + std::to_string(wire) + " thin=1");
                socks.back()->sendLine("JOIN WRLD T" + std::to_string(i + 1) + " " + std::to_string(kWorldPicks[i % 8]));
                CHECK(readUntil(*socks.back(), "") == "JOINED WRLD");
            }
            int thin = 0, member = 0;
            for (auto &sk : socks)
            {
                const auto match = worldMatch(*sk, due);
                (match.count("thin") ? thin : member) += 1;
            }
            if (wire < p::kWireWideSeats)
                CHECK(thin == p::kSceneSeatsByte && member == 1);
            else
                CHECK(thin == p::kSceneSeatsByte + 1 && member == 0);
        }
    }

    // a client that asks to only draw but does not know thin players (below proto::kWireThinPlayer) plays the fight as a member that runs it
    TEST(thin_player_needs_its_wire_level)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket t;
        hello(t, cfg.port, "b1", "wire=" + std::to_string(p::kWireThinPlayer - 1) + " thin=1");
        t.sendLine("JOIN WRLD Tia 2");
        CHECK(readUntil(t, "") == "JOINED WRLD");
        const auto match = worldMatch(t);
        CHECK(!match.count("thin"));
    }

    // Stream-first joins (docs/investigacoes/2026-12-07/tier1-rollback/README.md section 8.3). A joiner that runs the game and can start
    // on the stream (HELLO promote=1 at proto::kWireStreamFirst) takes its seat at once as a thin player (MATCH join=1 thin=1 promote=1)
    // and is given the fight's state by the copy all the same, for its game to catch up hidden while it draws the copy's frames
    TEST(stream_first_joiner_is_seated_at_once_and_gets_the_state)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        CHECK(match.count("thin") && match.at("thin") == "1" && match.count("join") && match.count("promote") && match.at("promote") == "1");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
        const uint32_t start = thinStartOf(tia.client);   // its ThinStart
        tia.play(start);
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));   // seated at once, as a thin player
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 10000));   // and the copy gives it the state
        PadState s;
        CHECK(waitFor([&] { return tia.client.arrived(0, start + 1u, s) && tia.client.arrived(0, from, s); }, 5000));   // its inputs, unbroken
        CHECK(copy->answered >= 1 && !state.empty() && tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // ServerConfig::stateAtFight: a stream-first joiner's state is asked once its game is at the fight (its first sample), so the state
    // does not share its line with the stage's load and is that much fresher when its game restores it; off, it is asked when it joins
    // ServerConfig::stateAtFight: what a stream-first joiner whose game reached the fight does about its state, from the room's transfer
    // and the first frame its inputs reach (its ThinStart, which may be 0 at a fight's very start)
    TEST(state_at_fight_ask_shares_only_a_state_its_inputs_reach_and_spares_a_kept_one_in_use)
    {
        using A = wotm_net::AtFightAsk;
        const auto ask = [](bool active, bool complete, bool cached, uint32_t asked, uint32_t floor, bool keptInUse) {
            return wotm_net::atFightAsk({active, complete, cached, false, asked}, floor, keptInUse);
        };
        // one on its way that nobody waits for any more (its joiners left: Transfer::unwanted) is not shared, as at a stream-first join
        // with the flag off (attachJoiner): a new one is begun
        CHECK(wotm_net::atFightAsk({true, false, false, true, 600}, 500, false) == A::Begin);
        CHECK(ask(true, false, false, 600, 500, false) == A::Share);   // on its way, of a frame its inputs reach
        CHECK(ask(true, false, false, 400, 500, false) == A::Wait);    // of an earlier frame: that one ends first
        CHECK(ask(true, true, false, 600, 500, false) == A::Wait);     // whole, about to be kept: then it is taken from there
        CHECK(ask(false, false, true, 600, 500, false) == A::Kept);    // kept, of a frame it reaches
        CHECK(ask(false, false, true, 400, 500, true) == A::Wait);     // kept, older, and others still take it: not cut off under them
        CHECK(ask(false, false, true, 400, 500, false) == A::Begin);   // kept, older, nobody on it: a new one
        CHECK(ask(false, false, false, 0, 0, false) == A::Begin);      // none: a new one, ThinStart 0 included
        CHECK(ask(true, false, false, 0, 0, false) == A::Share);
    }

    TEST(state_at_fight_asks_a_stream_first_joiners_state_at_its_first_sample)
    {
        for (const bool atFight : {false, true})
        {
            CopyStarts starts;
            ServerConfig cfg = thinPlayerConfig(starts);
            cfg.stateAtFight = atFight;
            RunningServer rs(cfg);
            LineSocket a, t;
            std::map<std::string, std::string> fight;
            auto ana = startWorldFight(cfg, a, fight);
            auto copy = playCopy(starts.wait());
            CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
            CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
            ThinPlayer tia;
            std::string err;
            CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
                  waitStartedRunning(tia.client, 5000));
            const uint32_t start = thinStartOf(tia.client);   // its ThinStart
            std::vector<uint8_t> state;
            uint32_t from = 0;
            if (atFight)
            {
                // its game loads the stage: no sample, and no state asked, past the frame a state asked at its join would have been of
                // (kClockLeadMs ahead, 2 s at 30 Hz) and then some
                CHECK(waitProgressing([&] { return copy->frame > start + 120u; }, [&] { return copy->frame.load(); }));
                CHECK(copy->client.snapshotAsked() == MatchClient::kNoFrame && copy->answered == 0 && !tia.client.snapshot(state, from));
            }
            else
                CHECK(waitFor([&] { return copy->answered >= 1; }, 10000));   // asked at the join, before any sample
            const uint32_t sampleAt = static_cast<uint32_t>(copy->frame);
            tia.play(start);
            CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 15000));
            CHECK(!atFight || from > sampleAt);   // a state of a frame after its game reached the fight
            PadState s;
            CHECK(waitFor([&] { return tia.client.arrived(0, start + 1u, s) && tia.client.arrived(0, from, s); }, 5000));   // inputs unbroken
            CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
        }
    }

    // the largest value of `field` (key=number) on the diag lines naming `player`
    uint32_t maxDiagField(const std::string &diag, const std::string &player, const std::string &field)
    {
        uint32_t most = 0;
        std::istringstream in(diag);
        for (std::string line; std::getline(in, line);)
            if (line.find(" player=" + player + " ") != std::string::npos)
                if (const size_t at = line.find(" " + field + "="); at != std::string::npos)
                    most = std::max(most, static_cast<uint32_t>(std::stoul(line.substr(at + field.size() + 2))));
        return most;
    }

    // A joiner that waits for its state while the fight runs (its upload takes 4 s here) gets the room's inputs and sends its acks at the
    // fight's pace, never faster: no packet that brings nothing new is answered with another, which made a waiting joiner and the server
    // trade packets as fast as the line went (a Windows CI run: 53475 of its packets in one diag window, 226 to 302 from the others).
    // Counted both ways on the server's diag lines (in_pkts, out_pkts), on ENet and on a WebSocket
    void checkCatchUpPackets(bool ws)
    {
        const fs::path dir = tempDir(ws ? "echows" : "echoenet");
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.diagDir = (dir / "diag").string();
        cfg.diagEveryMs = 1000;
        if (ws)
            cfg.wsPort = freePort();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        copy->answerDelay = std::chrono::milliseconds(4000);   // the joiner waits for its state, the fight running
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        CHECK(joinWorld(b, cfg.port, "Bia", 10) == "JOINED WRLD");
        auto bia = std::make_unique<WorldMember>();
        bia->joiner = true;
        ClientConfig cc = joinerConfig(cfg, worldMatch(b, worldMatchDue(cfg)));
        if (ws)
            cc.host = "ws://127.0.0.1:" + std::to_string(cfg.wsPort) + "/match";
        std::string err;
        CHECK(bia->client.start(cc, err) && waitStartedRunning(bia->client, 5000));
        bia->play();
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // the diag window it waited in is written
        const std::string diag = readDiagDir(dir / "diag");
        const uint32_t biaIn = maxDiagField(diag, "Bia", "in_pkts"), anaIn = maxDiagField(diag, "Ana", "in_pkts");
        const uint32_t biaOut = maxDiagField(diag, "Bia", "out_pkts"), anaOut = maxDiagField(diag, "Ana", "out_pkts");
        std::printf("  %s: Bia's packets in a diag window at most %u in, %u out; Ana's %u in, %u out\n", ws ? "WebSocket" : "ENet", biaIn, biaOut, anaIn,
                    anaOut);
        CHECK(anaIn > 0 && biaIn > 0 && biaIn <= 2u * anaIn + 30u);
        CHECK(anaOut > 0 && biaOut > 0 && biaOut <= 2u * anaOut + 30u);
        CHECK(!ana->failed && !bia->failed && !copy->failed);
    }
    TEST(catch_up_joiner_and_server_answer_no_packet_with_another_enet) { checkCatchUpPackets(false); }
    TEST(catch_up_joiner_and_server_answer_no_packet_with_another_websocket) { checkCatchUpPackets(true); }

    // ...and one whose first sample comes while a state of a frame before its inputs' start is on its way to another joiner waits for
    // that one to end, then gets one of its own (it cannot run from a frame before its ThinStart)
    TEST(state_at_fight_joiner_does_not_share_an_older_transfer)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.stateAtFight = true;
        RunningServer rs(cfg);
        LineSocket a, b, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        copy->answerDelay = std::chrono::milliseconds(8000);   // a slow upload: Bia's transfer stays open
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        auto bia = startJoiner(cfg, b, "Bia");   // its transfer asks for the state about 2 s ahead (kClockLeadMs)
        CHECK(waitFor([&] { return copy->client.snapshotAsked() != MatchClient::kNoFrame; }, 10000));
        const uint32_t biaAsked = copy->client.snapshotAsked();
        CHECK(waitProgressing([&] { return ana->frame > biaAsked + 30u; }, [&] { return ana->frame.load(); }));   // past that frame
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
              waitStartedRunning(tia.client, 5000));
        const uint32_t start = thinStartOf(tia.client);   // its ThinStart
        CHECK(start > biaAsked && bia->snapshotFrame == MatchClient::kNoFrame);   // Bia's transfer, of an earlier frame, still open
        tia.play(start);
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 30000));
        CHECK(from >= start && copy->answered >= 2);   // its own state, after Bia's
        PadState s;
        CHECK(waitFor([&] { return tia.client.arrived(0, from, s); }, 5000));
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // ...one whose first sample comes while a state of a frame its inputs reach is on its way to another joiner shares it (AtFightAsk::
    // Share): one upload for both
    TEST(state_at_fight_joiner_shares_a_transfer_its_inputs_reach)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.stateAtFight = true;
        RunningServer rs(cfg);
        LineSocket a, b, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        copy->answerDelay = std::chrono::milliseconds(8000);   // a slow upload: Bia's transfer stays open
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return copy->client.snapshotAsked() != MatchClient::kNoFrame; }, 10000));
        const uint32_t biaAsked = copy->client.snapshotAsked();   // about 2 s ahead (kClockLeadMs)
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
              waitStartedRunning(tia.client, 5000));
        const uint32_t start = thinStartOf(tia.client);   // its ThinStart
        CHECK(start <= biaAsked && bia->snapshotFrame == MatchClient::kNoFrame);   // Bia's, of a frame Tia's inputs reach, still open
        tia.play(start);
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 30000));
        CHECK(from == biaAsked && copy->answered == 1);   // Bia's state, one upload
        CHECK(waitFor([&] { return bia->snapshotFrame == biaAsked; }, 10000));
        PadState s;
        CHECK(waitFor([&] { return tia.client.arrived(0, from, s); }, 5000));
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed && !bia->failed);
    }

    // ...and one whose first sample comes once that state is whole and kept, with nobody taking it, takes the kept one (AtFightAsk::Kept)
    TEST(state_at_fight_joiner_takes_a_kept_state_its_inputs_reach)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.stateAtFight = true;
        RunningServer rs(cfg);
        LineSocket a, b, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return copy->client.snapshotAsked() != MatchClient::kNoFrame; }, 10000));
        const uint32_t biaAsked = copy->client.snapshotAsked();
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");   // before that frame: its inputs reach it
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
              waitStartedRunning(tia.client, 5000));
        const uint32_t start = thinStartOf(tia.client);   // its ThinStart
        CHECK(start <= biaAsked);
        CHECK(waitFor([&] { return bia->snapshotFrame == biaAsked; }, 15000));   // Bia has it: the state is kept, nobody on it
        tia.play(start);   // its first sample only now
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 15000));
        CHECK(from == biaAsked && copy->answered == 1);   // the kept state, no second upload
        PadState s;
        CHECK(waitFor([&] { return tia.client.arrived(0, from, s); }, 5000));
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed && !bia->failed);
    }

    // a drop-in state travels packed (wotm_net_statezip.hpp): the donor's MatchClient packs it, the server relays the packed bytes, and the
    // joiner's unpacks it, byte for byte what the donor's game gave, with far fewer bytes on the joiner's line
    TEST(dropin_state_arrives_packed_and_unpacks_exactly)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        copy->state = stateLike(size_t(3) << 20);
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
              waitStartedRunning(tia.client, 5000));
        tia.play(tia.client.firstMissing());
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 20000));
        CHECK(state == copy->state && tia.client.snapshotRefusal().empty());
        CHECK(tia.client.snapshotBytesReceived() < copy->state.size() / 2);
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // a thin seat taken mid-fight gets none of the copy's frames while its game loads the stage (it sends no samples yet), so they do not
    // share its line with the load; its first sample (its game is at the fight and draws) starts them
    TEST(thin_joiner_gets_frames_from_its_first_sample)
    {
        for (const char *how : {"promote=1", "thin=1"})
        {
            CopyStarts starts;
            ServerConfig cfg = thinPlayerConfig(starts);
            RunningServer rs(cfg);
            LineSocket a, t;
            std::map<std::string, std::string> fight;
            auto ana = startWorldFight(cfg, a, fight);
            auto copy = playCopy(starts.wait());
            SeatSceneSender sender(*copy);
            CHECK(waitFor([&] { return ana->frame > 100; }, 15000));
            CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", how) == "JOINED WRLD");
            const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
            CHECK(match.count("thin") && match.at("thin") == "1" && match.count("join"));
            ThinPlayer tia;
            std::string err;
            CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
            const uint32_t loadingFrom = static_cast<uint32_t>(copy->frame);
            CHECK(waitFor([&] { return copy->frame > loadingFrom + 30u; }, 5000));   // a second of the copy's frames while it loads
            CHECK(tia.client.sceneStats().frames == 0u);
            tia.play(tia.client.firstMissing());
            CHECK(waitFor([&] { return tia.client.sceneStats().frames >= 2u; }, 5000));
            CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
        }
    }

    // On a big-map stage a page that would join on the stream first stays a thin player: its own game cannot keep a big map's pace
    // (docs/investigacoes/2026-12-16/bigmap-join/README.md), so the MATCH line says thin=1 and no promote=1, mid-fight and at the start
    TEST(stream_first_joiner_stays_thin_on_a_big_map)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";   // starts on 1, the big map
        cfg.bigMapStages = "1";
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "ram=128") == "JOINED WRLD");
        auto ana = playWorldMember(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(fight.at("bigmap") == "1" && !fight.count("thin"));   // Ana asked for no stream: a member, as before
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1 demote=1 ram=128") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        CHECK(match.count("thin") && match.at("thin") == "1" && match.count("join") && !match.count("promote"));
        CHECK(!ana->failed && !copy->failed);
    }
    TEST(stream_first_member_starts_thin_on_a_big_map)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";   // starts on 1, the big map
        cfg.bigMapStages = "1";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "promote=1 demote=1 ram=128") == "JOINED WRLD");
        const auto match = worldMatch(a);
        CHECK(match.at("bigmap") == "1" && match.count("thin") && match.at("thin") == "1" && !match.count("promote"));
    }
    // ...but only when a copy can start to draw the fight: with the copy on a copy host and none connected (the VM asleep or booting), a
    // thin page would be taken out at frame 0 with the copy's failure, so the stream-first member keeps its game, as off a big map
    TEST(stream_first_member_keeps_its_game_on_a_big_map_with_no_copy_to_start)
    {
        const fs::path dir = tempDir("bigmapnocopy");
        ServerConfig cfg = hostedCopyConfig(dir);   // the copy only from a copy host: none here
        cfg.serverClock = true;
        cfg.thinStream = true;
        cfg.worldStages = "1,4";   // starts on 1, the big map
        cfg.bigMapStages = "1";
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "promote=1 demote=1 ram=128") == "JOINED WRLD");
        auto ana = playWorldMember(cfg, a, fight);
        CHECK(fight.at("bigmap") == "1" && !fight.count("thin"));
        CHECK(waitFor([&] { return ana->frame > 100; }, 15000));   // the fight runs
        CHECK(!ana->failed);
    }

    // A phone (HELLO hz=30) that says it can load big maps (ram=128: a page opened with WOTM_BIGMAP_PHONE=1, web/lobby.js bigMapBlock)
    // plays a big map only on the copy's stream, never its own game: it is let in when it asks for the stream and a copy can start
    TEST(phone_on_the_stream_starts_thin_on_a_big_map)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";   // starts on 1, the big map
        cfg.bigMapStages = "1";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
        const auto match = worldMatch(a);
        CHECK(match.at("bigmap") == "1" && match.count("thin") && match.at("thin") == "1" && !match.count("promote"));
    }
    // ...and waits for the next fight when it would run its own game in the running big one: it asked for no stream, or no copy can
    // start to draw
    TEST(phone_that_would_run_its_own_game_waits_out_a_big_fight)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        RunningServer rs(cfg);
        LineSocket keeper, a;
        CHECK(joinWorld(keeper, cfg.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");   // a computer that plays the big map holds the city
        CHECK(worldMatch(keeper).at("bigmap") == "1");   // its fight runs, big
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 ram=128") == "JOINED WRLD");
        CHECK(readUntil(a, "WORLD WRLD").find(" wait=bigmap") != std::string::npos);

        const fs::path dir = tempDir("bigmapphone");
        ServerConfig hosted = hostedCopyConfig(dir);   // the copy only from a copy host: none here
        hosted.port = static_cast<uint16_t>(cfg.port + 1);
        hosted.serverClock = hosted.thinStream = true;
        hosted.worldStages = "1,4";
        hosted.bigMapStages = "1";
        hosted.worldRotateMs = 60000;
        RunningServer rh(hosted);
        LineSocket k2, b;
        CHECK(joinWorld(k2, hosted.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(k2).at("bigmap") == "1");
        CHECK(joinWorld(b, hosted.port, "Bia", 4, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
        CHECK(readUntil(b, "WORLD WRLD").find(" wait=bigmap") != std::string::npos);
    }
    // a phone with no copy's stream to play a big map on does not play the big version: the rotation keeps the big-map city and its
    // fight plays the stock version, and the list does not tell it the world's city is one
    TEST(phone_without_the_stream_plays_a_big_map_city_s_stock_version)
    {
        ServerConfig cfg = rotatingWorldConfig();   // 9, 4, 1: 9 is followed by 4; no copy, no stream
        cfg.bigMapStages = "4";
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 ram=128") == "JOINED WRLD");
        CHECK(worldMatch(a).at("stage") == "9");
        CHECK(linesUntil(a, "LEFT WRLD").find("WORLD WRLD rotating stage=9 next=4") != std::string::npos);

        ServerConfig listed = rotatingWorldConfig();   // starts on 9, a big map
        listed.port = static_cast<uint16_t>(cfg.port + 1);
        listed.worldRotateMs = 60000;
        listed.bigMapStages = "9";
        RunningServer rl(listed);
        LineSocket ph;
        hello(ph, listed.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 promote=1 ram=128");
        ph.sendLine("LIST");
        CHECK(readUntil(ph, "LOBBY").find("bigmap") == std::string::npos);
    }
    // the big-map list is the world's: a lobby of its own plays a city's stock version, so a phone joins one on that city and picks it
    TEST(phone_plays_the_stock_city_in_a_lobby_of_its_own)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.bigMapStages = "4";
        RunningServer rs(cfg);
        LineSocket big;
        hello(big, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " ram=128");
        const std::string code = createLobby(big, "Big", "Bia", 4);
        CHECK(!code.empty());
        big.sendLine("SET stage=4");
        CHECK(!linesUntil(big, "SETTINGS " + code + " stage=4").empty());
        LineSocket phone;
        hello(phone, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 promote=1 ram=128");
        phone.sendLine("JOIN " + code + " Ana 3");
        CHECK(readUntil(phone, "JOINED").rfind("JOINED", 0) == 0);
        LineSocket owner;
        hello(owner, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 promote=1 ram=128");
        const std::string own = createLobby(owner, "Own", "Ola", 2);
        CHECK(!own.empty());
        owner.sendLine("SET stage=4");
        CHECK(!linesUntil(owner, "SETTINGS " + own + " stage=4").empty());
    }
    // a fight on a big map already running with no copy drawing it (its copy could not start, though copies can): a phone that comes
    // now would run its own game there, as a fighter or a watcher, so it is refused
    TEST(phone_waits_out_a_running_big_map_fight_no_copy_draws)
    {
        CopyStarts starts;
        starts.startable = false;   // the fight's copy fails to start
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        RunningServer rs(cfg);
        LineSocket keeper, a, w;
        CHECK(joinWorld(keeper, cfg.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(keeper).at("stage") == "1");
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
        CHECK(readUntil(a, "WORLD WRLD").find(" wait=bigmap") != std::string::npos);
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 thin=1 ram=128");   // a watcher wants this fight: refused
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "").rfind("ERROR bigmap-ram ", 0) == 0);
    }
#ifndef _WIN32
    // a phone joined a waiting big-map city while a copy host was there, and the host left before the fight: the fight plays the city's
    // stock version rather than start the phone's own game on the big map
    TEST(phone_whose_copy_host_left_before_the_fight_plays_the_stock_version)
    {
        const fs::path dir = tempDir("bigmaphostleft");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.serverClock = cfg.thinStream = true;
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        HandMadeHost host;
        CHECK(proveCopyHost(host, cfg.copyPort));
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
        CHECK(readUntil(a, "SETTINGS").find("stage=1 ") != std::string::npos);   // on the stream it plays the big map
        host.s.close();
        const auto match = worldMatch(a);
        CHECK(match.at("stage") == "1" && !match.count("bigmap"));
    }
#endif
    // the one rule every big-map check asks (admission, watching, the world's city, a fight being made, a lobby's stage): a game that
    // loads big maps, and a 30 Hz device only where the copy's stream draws it
    TEST(phone_big_map_rule_table)
    {
        namespace ws = wotm::worldstages;
        using P = ws::BigMapPlay;
        using F = ws::BigMapFight;
        struct Row
        {
            const char *what;
            ws::BigMapFacts f;
            P want;
        };
        const auto facts = [](int ram, bool half, F fight, bool asks, bool streams, bool canStart, bool thin, bool copy) {
            ws::BigMapFacts f;
            f.ramMb = ram, f.halfRate = half, f.fight = fight, f.asksStream = asks, f.worldStreams = streams, f.copyCanStart = canStart;
            f.thin = thin, f.copyDraws = copy;
            return f;
        };
        const Row rows[] = {
            {"64 MB, before a fight", facts(64, false, F::none, true, true, true, false, false), P::noRam},
            {"64 MB, in a fight, thin", facts(64, true, F::running, true, true, true, true, true), P::noRam},
            {"128 MB at 60 Hz, nothing streams", facts(128, false, F::none, false, false, false, false, false), P::plays},
            {"128 MB at 60 Hz, in a fight", facts(128, false, F::running, false, false, false, false, false), P::plays},
            {"30 Hz, before: asks, streams, a copy can start", facts(128, true, F::none, true, true, true, false, false), P::plays},
            {"30 Hz, before: asks no stream", facts(128, true, F::none, false, true, true, false, false), P::noStream},
            {"30 Hz, before: the world does not stream (a lobby, a delay, no clock)", facts(128, true, F::none, true, false, true, false, false), P::noStream},
            {"30 Hz, before: no copy can start", facts(128, true, F::none, true, true, false, false, false), P::noStream},
            {"30 Hz, being made: thin seat, a copy can start", facts(128, true, F::making, false, false, false, true, true), P::plays},
            {"30 Hz, being made: its seat not thin", facts(128, true, F::making, true, true, true, false, true), P::noStream},
            {"30 Hz, being made: no copy can start", facts(128, true, F::making, true, true, true, true, false), P::noStream},
            {"30 Hz, running: thin, the copy draws", facts(128, true, F::running, false, false, false, true, true), P::plays},
            {"30 Hz, running: thin, no copy", facts(128, true, F::running, true, true, true, true, false), P::noStream},
            {"30 Hz, running: not thin", facts(128, true, F::running, true, true, true, false, true), P::noStream},
        };
        for (const Row &r : rows)
            if (ws::bigMapPlay(r.f) != r.want)
            {
                std::fprintf(stderr, "  rule row: %s\n", r.what);
                CHECK(ws::bigMapPlay(r.f) == r.want);
            }
        // the refusal says why: a game without the RAM, or a 30 Hz device the stream can't carry there (not "this one has 128")
        CHECK(ws::bigMapRefusal("1", true, 64).find("this one has 64") != std::string::npos);
        const std::string stream = ws::bigMapRefusal("1", true, 128, P::noStream);
        CHECK(stream.rfind("bigmap-ram this world's city, stage 1, is a big map", 0) == 0);
        CHECK(stream.find("server's stream") != std::string::npos && stream.find("128") == std::string::npos);
    }
    // a fight on a big-map city about to start with a 30 Hz fighter it would not draw (the clock is off: a member's build does not know
    // it, so no seat is thin) moves to a city that is none; the refusal a 30 Hz device with 128 MB gets names the stream, not the RAM
    TEST(phone_whose_fight_would_not_draw_it_plays_the_stock_version)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        cfg.worldStartWaitMs = 1500;
        RunningServer rs(cfg);
        LineSocket old, a;
        hello(old, cfg.port, "b1", "wire=" + std::to_string(p::kWireClock - 1) + " ram=128");
        old.sendLine("JOIN WRLD Kai 2");
        CHECK(readUntil(old, "") == "JOINED WRLD");
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
        const auto match = worldMatch(a);
        CHECK(match.at("stage") == "1" && !match.count("bigmap"));

        ServerConfig plain = rotatingWorldConfig();   // no stream at all: starts on 9, a big map, which a 128 MB computer holds
        plain.port = static_cast<uint16_t>(cfg.port + 1);
        plain.worldRotateMs = 60000;
        plain.bigMapStages = "9";
        RunningServer rp(plain);
        LineSocket k, b;
        CHECK(joinWorld(k, plain.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(k).at("bigmap") == "1");   // its fight runs, big
        CHECK(joinWorld(b, plain.port, "Bia", 4, "b1", "hz=30 ram=128") == "JOINED WRLD");
        CHECK(readUntil(b, "WORLD WRLD").find(" wait=bigmap") != std::string::npos);
    }
    // with a spectate delay nobody watches on the stream: a 30 Hz device that asks to watch a big-map city is refused before the fight
    TEST(phone_watcher_is_refused_a_big_map_where_spectators_see_the_past)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        cfg.worldStartWaitMs = 60000;
        cfg.spectateDelayMs = 1000;
        RunningServer rs(cfg);
        LineSocket k, w;
        CHECK(joinWorld(k, cfg.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        hello(w, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 thin=1 ram=128");
        w.sendLine("WATCH WRLD Wes");
        CHECK(readUntil(w, "").rfind("ERROR bigmap-ram ", 0) == 0);
    }
    // the world picks its next city by who can play the next fight there, not by the fight it has now: phones that fight on a stock city
    // with their own game (no stream on a stock city) can play the big map next on the stream, so the rotation goes there
    TEST(phone_on_a_stock_city_counts_for_the_next_city_on_a_big_map)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "9,1,4";   // 9 is followed by 1, the big map
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 1500;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
        const auto fight = worldMatch(a);
        CHECK(fight.at("stage") == "9" && !fight.count("thin"));
        CHECK(linesUntil(a, "LEFT WRLD").find("WORLD WRLD rotating stage=9 next=1") != std::string::npos);
    }
    // a join that restarts a big-map fight (bots off) is asked about the fight it restarts, in which a phone that asks for the stream is
    // drawn thin: it is let in
    TEST(phone_joining_a_big_map_fight_that_restarts_is_asked_about_the_next_fight)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        cfg.worldBots = false;   // a joiner restarts the fight on the same city
        RunningServer rs(cfg);
        LineSocket keeper, a;
        CHECK(joinWorld(keeper, cfg.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(keeper).at("stage") == "1");
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");
    }
    // a full world says so to a phone, whatever the big map: the place is what it lacks
    TEST(phone_refused_by_a_full_world_hears_that_it_is_full)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        cfg.maxPlayers = 2;
        RunningServer rs(cfg);
        LineSocket k, b, a;
        CHECK(joinWorld(k, cfg.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bob", 4, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(k).at("stage") == "1");
        CHECK(joinWorld(a, cfg.port, "Ana", 3, "b1", "hz=30 promote=1 demote=1 ram=128").rfind("ERROR world-full ", 0) == 0);
    }
    // the list tells a phone that would be drawn on the stream that the world's running fight is on a big map, so it warms its 128 MB game
    TEST(phone_hears_in_the_list_that_a_running_fight_is_on_a_big_map)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        RunningServer rs(cfg);
        LineSocket k, ph;
        CHECK(joinWorld(k, cfg.port, "Kai", 2, "b1", "ram=128") == "JOINED WRLD");
        CHECK(worldMatch(k).at("stage") == "1");
        hello(ph, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 promote=1 ram=128");
        ph.sendLine("LIST");
        CHECK(readUntil(ph, "LOBBY WRLD").find(" bigmap=1") != std::string::npos);
    }
    // a client is asked about its own seat only in the lobby it is in: one that played under a name in a lobby of its own, left it and joins
    // the world under another, is asked as a joiner, not by the seat a world player of its old name holds
    TEST(phone_joining_is_not_judged_by_another_players_seat_of_its_old_name)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.worldStages = "1,4";
        cfg.bigMapStages = "1";
        cfg.worldRotateMs = 60000;
        RunningServer rs(cfg);
        LineSocket keeper, kai, x;
        CHECK(joinWorld(keeper, cfg.port, "Bob", 4, "b1", "ram=128") == "JOINED WRLD");
        CHECK(joinWorld(kai, cfg.port, "Kai", 2, "b1", "hz=30 promote=1 demote=1 ram=128") == "JOINED WRLD");   // a phone, thin
        CHECK(worldMatch(kai).count("thin"));
        hello(x, cfg.port, "b1", "wire=" + std::to_string(p::kWire) + " hz=30 ram=128");   // no stream asked: it would run its own game
        const std::string code = createLobby(x, "Own", "Kai", 2);
        CHECK(!code.empty());
        x.sendLine("LEAVE");
        CHECK(readUntil(x, "LEFT") == "LEFT " + code);
        x.sendLine("JOIN WRLD Ana 3");
        CHECK(readUntil(x, "") == "JOINED WRLD");   // asked as a joiner: it can't play the big fight, so it waits
        CHECK(readUntil(x, "WORLD WRLD").find(" wait=bigmap") != std::string::npos);
    }

    // a stream-first joiner that joins while the copy's state is on its way to another joiner gets that state, saved before the frame
    // being sealed when it came: its inputs then start at the state's frame, so its game can run from there
    TEST(stream_first_joiner_sharing_a_transfer_gets_inputs_from_the_states_frame)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, b, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        copy->answerDelay = std::chrono::milliseconds(5000);   // a slow upload: the transfer stays open
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        auto bia = startJoiner(cfg, b, "Bia");   // its transfer asks for the state about 2 s ahead (kClockLeadMs)
        std::this_thread::sleep_for(std::chrono::milliseconds(3000));   // past that frame
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
              waitStartedRunning(tia.client, 5000));
        tia.play(tia.client.firstMissing());
        std::vector<uint8_t> state;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(state, from); }, 15000));
        PadState s;   // Ana's input at the state's frame, as the copy ran it (what its game will run from)
        CHECK(waitFor([&] { return tia.client.arrived(0, from, s); }, 5000));
        const std::vector<PadState> ran = copy->inputsOf(from);   // (it waits up to 3 s for the copy to run that frame)
        CHECK(!ran.empty() && tia.client.input(0, from) == ran.at(0));
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // a client below proto::kWireStreamFirst that says promote=1 joins as a member that takes the state before its seat, as before
    TEST(stream_first_joiner_needs_its_wire_level)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 60; }, 15000));
        hello(t, cfg.port, "b1", "wire=" + std::to_string(p::kWireStreamFirst - 1) + " promote=1");
        t.sendLine("JOIN WRLD Tia 2");
        CHECK(readUntil(t, "") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        CHECK(match.count("join") && !match.count("thin") && !match.count("promote"));
    }


    // a fight on the server clock with Ana in it and its copy running, and Tia joined on the stream first with the fight's state (her
    // game, catching up hidden, would send its hashes from here)
    struct StreamFirstJoin
    {
        CopyStarts starts;
        ServerConfig cfg;
        RunningServer rs;
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        std::unique_ptr<WorldMember> ana, copy;
        ThinPlayer tia;
        uint32_t seat = 0, takeover = MatchClient::kNoFrame;
        // keepSeats: ServerConfig::copyStallKeepsSeats; lostMs: its copyLostMs (0: the default); restart: ServerConfig::copyRestart
        explicit StreamFirstJoin(bool keepSeats = false, int lostMs = 0, bool restart = false)
            : cfg(configFor(starts, keepSeats, lostMs, restart)), rs(cfg)
        {
            ana = startWorldFight(cfg, a, fight);
            copy = playCopy(starts.wait());
            // the fight's pace is the machine's: waited for while it moves
            CHECK(waitProgressing([&] { return ana->frame > 300; }, [&] { return ana->frame.load(); }));
            CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
            std::string err;
            CHECK(tia.client.start(joinerConfig(cfg, p::keyValues(p::words(readUntil(t, "MATCH")))), err) &&
                  waitStartedRunning(tia.client, 5000));
            tia.play(tia.client.firstMissing());
            std::vector<uint8_t> state;
            uint32_t from = 0;
            CHECK(waitProgressing([&] { return tia.client.snapshot(state, from) && tia.client.takeoverFrame() != MatchClient::kNoFrame; },
                                  [&] { return ana->frame.load(); }, 5000, 60000));
            seat = static_cast<uint32_t>(tia.client.localPlayer()), takeover = tia.client.takeoverFrame();
        }
        // the first frame Tia's hashes check at, a few hash frames past the copy's (the room has not judged it yet)
        uint32_t ahead() const { return (static_cast<uint32_t>(copy->frame) / WorldMember::kHashEvery + 4u) * WorldMember::kHashEvery; }
        static ServerConfig configFor(CopyStarts &s, bool keepSeats, int lostMs, bool restart)
        {
            ServerConfig c = thinPlayerConfig(s);
            c.copyStallKeepsSeats = keepSeats;
            c.copyRestart = restart;
            if (lostMs > 0)
                c.copyLostMs = lostMs;
            return c;
        }
    };

    // ServerConfig::copyStallKeepsSeats: a copy whose hash is copyBehindMs late is only late (event=sim_late): the frames are judged
    // without it, it keeps drawing, and once a hash of its comes for a frame the room has not judged yet it referees again
    // (event=sim_caught_up), its hashes of the frames judged meanwhile checked against the room's
    TEST(copy_stall_late_copy_stays_and_referees_again)
    {
        const fs::path dir = tempDir("copylate");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        cfg.copyStallKeepsSeats = true;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();   // its game stops; its connection stays
        CHECK(waitForDiag(dir, "event=sim_late").find("event=sim_late") != std::string::npos);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(readDiagDir(dir).find("event=sim_gone") == std::string::npos);
        copy->stop = false;
        copy->pace = std::chrono::milliseconds(1);   // it runs again, faster than the room (a headless copy is unpaced): it catches up
        copy->play();
        CHECK(waitForDiag(dir, "event=sim_caught_up").find("event=sim_caught_up") != std::string::npos);
        CHECK(readDiagDir(dir).find("event=sim_gone") == std::string::npos && !ana->failed && !copy->failed);
    }

    // a copy late for ServerConfig::copyLostMs is out (event=sim_gone why=behind), and a thin player, whose game is the copy's drawing,
    // goes with it
    TEST(copy_stall_copy_late_too_long_is_out_with_the_thin_players)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.copyBehindMs = 1000;
        cfg.copyStallKeepsSeats = true;
        cfg.copyLostMs = 3000;
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, worldMatch(t)), err) && waitStartedRunning(tia.client, 5000));
        tia.play(tia.client.firstMissing());
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        copy->halt();
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));   // late (1 s), not lost (3 s): Tia keeps her seat
        CHECK(tia.client.status() == MatchClient::Status::Running);
        CHECK(waitFor([&] { return tia.client.status() != MatchClient::Status::Running; }, 10000));
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 60; }, 10000) && !ana->failed);
    }

    // when the copy leaves, a stream-first joiner (its game holds the state and catches up hidden) keeps its seat and runs the game once
    // it says so (Promote), as it would with the copy; without ServerConfig::copyStallKeepsSeats it is taken out with the copy.
    // `failedRestart`: ServerConfig::copyRestart is on and the copy started again fails to start
    bool streamFirstJoinerOutlivesTheCopy(bool keep, bool failedRestart = false)
    {
        StreamFirstJoin j(keep, 0, failedRestart);
        if (failedRestart)
            j.starts.startable = false;
        j.copy->client.stop();   // the copy leaves (its process ended)
        if (failedRestart)
            CHECK(!j.starts.wait(2).empty());   // the server tried to start it again
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        if (j.tia.client.status() != MatchClient::Status::Running)
            return false;
        const uint32_t at = (static_cast<uint32_t>(j.ana->frame) / WorldMember::kHashEvery + 4u) * WorldMember::kHashEvery;
        j.tia.client.promote(at);
        for (uint32_t f = at; f < at + 4u * WorldMember::kHashEvery; f += WorldMember::kHashEvery)
            j.tia.client.sendHash(f, j.ana->hashOf(f));
        CHECK(waitProgressing([&] { return j.ana->frame > at + 5u * WorldMember::kHashEvery; }, [&] { return j.ana->frame.load(); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(!j.ana->failed);
        return j.tia.client.status() == MatchClient::Status::Running;
    }

    TEST(copy_stall_stream_first_joiner_outlives_the_copy)
    {
        CHECK(streamFirstJoinerOutlivesTheCopy(true));
    }

    TEST(copy_stall_off_stream_first_joiner_goes_with_the_copy)
    {
        CHECK(!streamFirstJoinerOutlivesTheCopy(false));
    }

    // a copy started again (ServerConfig::copyRestart) that fails to start leaves the seats as a copy that left with no restart does:
    // with copyStallKeepsSeats the stream-first joiner keeps its seat and runs the game
    TEST(copy_restart_that_fails_to_start_keeps_a_seat_whose_game_runs)
    {
        CHECK(streamFirstJoinerOutlivesTheCopy(true, true));
    }

    // a late copy donates nothing (its state is behind the room's): a joiner meanwhile gets the state from a member
    TEST(copy_stall_late_copy_is_asked_for_no_state)
    {
        const fs::path dir = tempDir("copylatedonor");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        cfg.copyStallKeepsSeats = true;
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();
        CHECK(waitForDiag(dir, "event=sim_late").find("event=sim_late") != std::string::npos);
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        CHECK(ana->answered == 1 && copy->answered == 0 && !ana->failed && !bia->failed);
    }

    // a late copy whose state differs when it comes back from the room's, which two members agreed on without it, is out
    TEST(copy_stall_late_copy_that_differs_is_out)
    {
        const fs::path dir = tempDir("copylatediffers");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        cfg.copyStallKeepsSeats = true;
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();
        CHECK(waitForDiag(dir, "event=sim_late").find("event=sim_late") != std::string::npos);
        copy->hashSalt = 1;   // what it computes from here differs from the room's
        copy->stop = false;
        copy->pace = std::chrono::milliseconds(1);
        copy->play();
        CHECK(waitForDiag(dir, "event=sim_gone").find("why=its") != std::string::npos);
        CHECK(readDiagDir(dir).find("event=sim_caught_up") == std::string::npos && !ana->failed);
    }

    // a seat kept when the copy left whose game never says it runs (no Promote) goes ServerConfig::copyLostMs after the copy did
    TEST(copy_stall_kept_seat_that_never_takes_over_goes)
    {
        StreamFirstJoin j(true, 3000);
        j.copy->client.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(j.tia.client.status() == MatchClient::Status::Running);
        CHECK(waitFor([&] { return j.tia.client.status() != MatchClient::Status::Running; }, 30000));
        CHECK(j.tia.client.message().find("did not take over") != std::string::npos && !j.ana->failed);
    }

    // a joiner that runs the game and would join on the stream first (promote=1) while the copy is late joins as one that runs the game
    // from the start (no thin seat on a stalled stream), with a member's state
    TEST(copy_stall_stream_first_joiner_joins_from_a_member_while_the_copy_is_late)
    {
        const fs::path dir = tempDir("copylatejoin");
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        cfg.copyStallKeepsSeats = true;
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();
        CHECK(waitForDiag(dir, "event=sim_late").find("event=sim_late") != std::string::npos);
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        const auto match = worldMatch(t, worldMatchDue(cfg));
        CHECK(match.count("join") && !match.count("thin") && !match.count("promote"));
        auto tia = std::make_unique<WorldMember>();
        tia->joiner = true;
        std::string err;
        CHECK(tia->client.start(joinerConfig(cfg, match), err) && tia->client.waitStarted(5000));
        tia->play();
        CHECK(waitFor([&] { return tia->client.takeoverFrame() != MatchClient::kNoFrame; }, 10000));
        CHECK(ana->answered == 1 && copy->answered == 0 && !ana->failed && !tia->failed);
    }

    // a late copy that comes back with a state that differs from frames the members judged without it: two members or more that agreed
    // on those frames are right and the copy is out; one alone is not corroborated, and the copy (it refereed the room before) stays
    // and the member is out, or repaired with the copy's state when its client can take it (`repairable`: HELLO repair=1).
    // `copyPaceMs`: the copy comes back running a frame in that many ms, slower than the room (30 Hz), so it never catches up and is
    // lost after copyLostMs (15 s here); 0: it comes back unpaced and catches up
    std::string lateCopyMeetsADivergedRoom(int divergedMembers, bool repairable = false, int copyPaceMs = 0)
    {
        const fs::path dir = tempDir("copylatediverged");
        CopyStarts starts;
        ServerConfig cfg = copyConfig(starts);
        cfg.diagDir = dir.string();
        cfg.copyBehindMs = 1000;
        cfg.copyStallKeepsSeats = true;
        cfg.worldStartWaitMs = 600;
        if (copyPaceMs > 0)
            cfg.copyLostMs = 15000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        const std::vector<std::string> names = divergedMembers == 1 ? std::vector<std::string>{"Ana"} : std::vector<std::string>{"Ana", "Bia"};
        auto ms = startWorldMembers(cfg, names, lines, {}, true, {repairable ? "repair=1" : ""});
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }));
        copy->halt();
        CHECK(waitForDiag(dir, "event=sim_late").find("event=sim_late") != std::string::npos);
        const uint32_t from = (static_cast<uint32_t>(ms[0]->frame) / WorldMember::kHashEvery + 2u) * WorldMember::kHashEvery;
        for (auto &m : ms)
            m->wrongFrom = from;   // the members' state goes wrong alike while the copy is late
        CHECK(waitFor([&] { return ms[0]->frame > from + 4u * WorldMember::kHashEvery; }, 10000));
        copy->stop = false;
        copy->pace = std::chrono::milliseconds(copyPaceMs > 0 ? copyPaceMs : 1);
        copy->play();
        if (copyPaceMs > 0)   // the copy upheld once, then lost: the member being repaired plays on
        {
            CHECK(waitFor([&] { return readDiagDir(dir).find("event=sim_gone") != std::string::npos; }, 30000));
            CHECK(readDiagDir(dir).find("why=behind") != std::string::npos);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            return readDiagDir(dir);
        }
        CHECK(waitFor([&] { return readDiagDir(dir).find("event=sim_gone") != std::string::npos ||
                                   readDiagDir(dir).find("event=repair ") != std::string::npos ||
                                   ms[0]->client.status() != MatchClient::Status::Running; }, 15000));
        // the copy's later hashes of the frames judged without it differ too (it catches up within this)
        std::this_thread::sleep_for(std::chrono::milliseconds(repairable ? 1500 : 300));
        return readDiagDir(dir);
    }

    TEST(copy_stall_returning_copy_beats_a_lone_diverged_member)
    {
        const std::string diag = lateCopyMeetsADivergedRoom(1);
        CHECK(diag.find("event=sim_upheld") != std::string::npos && diag.find("event=desync_out player=Ana") != std::string::npos);
        CHECK(diag.find("why=its") == std::string::npos);   // (the copy leaves only with the fight, Ana its last member)
    }

    // a lone member its client can repair is repaired once, with the copy's state once the copy caught up (a late copy donates nothing),
    // and the copy's next hashes that differ from it (its state is on its way) take it out no more
    TEST(copy_stall_returning_copy_repairs_a_lone_diverged_member)
    {
        const std::string diag = lateCopyMeetsADivergedRoom(1, true);
        CHECK(diag.find("event=sim_upheld") != std::string::npos && diag.find("event=repair player=Ana") != std::string::npos);
        CHECK(diag.find("event=drop_in_state_asked donors=(server)") != std::string::npos);
        CHECK(diag.find("event=desync_out") == std::string::npos && diag.find("why=its") == std::string::npos);
        CHECK(diag.find("event=left player=Ana") == std::string::npos);
    }

    // a copy lost (copyLostMs) while a lone member's repair waits for its state leaves that member playing on with its own state: nobody
    // can send it one, and the copy that said it differs is gone
    TEST(copy_stall_member_waiting_for_a_lost_copys_state_plays_on)
    {
        const std::string diag = lateCopyMeetsADivergedRoom(1, true, 40);
        CHECK(diag.find("event=sim_upheld") != std::string::npos && diag.find("event=repair player=Ana") != std::string::npos);
        CHECK(diag.find("event=desync_out") == std::string::npos && diag.find("event=left player=Ana") == std::string::npos);
    }

    TEST(copy_stall_returning_copy_is_out_against_two_members_that_agree)
    {
        const std::string diag = lateCopyMeetsADivergedRoom(2);
        CHECK(diag.find("why=its") != std::string::npos && diag.find("event=sim_upheld") == std::string::npos);
    }

    // with ServerConfig::copyStallKeepsSeats a member demoted to the stream keeps its seat when the copy leaves (its game runs hidden),
    // and runs the game again once it says so; without it the member goes with the copy
    TEST(copy_stall_demoted_member_outlives_the_copy)
    {
        DemoteFight f("", true);
        f.bia->halt();
        CHECK(waitFor([&] { return f.bia->client.demotedAt() != MatchClient::kNoFrame; }, 6000));
        StreamSampling sampling(f.bia->client);
        f.copy->client.stop();   // the copy leaves
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(f.bia->client.status() == MatchClient::Status::Running);
        const uint32_t at = (static_cast<uint32_t>(f.ana->frame) / WorldMember::kHashEvery + 4u) * WorldMember::kHashEvery;
        f.bia->client.promote(at);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(f.bia->client.status() == MatchClient::Status::Running && f.ana->client.status() == MatchClient::Status::Running);
    }

    // a fight on the server clock with Ana in it and its copy drawing, a thin spectator (Wes) and a thin player (Tia) on that drawing.
    // restart: ServerConfig::copyRestart; lostMs: its copyLostMs (0: the default)
    struct ThinSeatsOnCopy
    {
        fs::path dir = tempDir("copyrestart");
        CopyStarts starts;
        ServerConfig cfg;
        RunningServer rs;
        LineSocket a, w, t;
        std::map<std::string, std::string> fight;
        std::unique_ptr<WorldMember> ana, copy;
        std::unique_ptr<SceneSender> drawing;
        MatchClient wes;
        ThinPlayer tia;
        explicit ThinSeatsOnCopy(bool restart, int lostMs = 0) : cfg(configFor(starts, dir, restart, lostMs)), rs(cfg)
        {
            ana = startWorldFight(cfg, a, fight);
            copy = playCopy(starts.wait());
            drawing = std::make_unique<SceneSender>(*copy);
            CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
            ClientConfig c = joinerConfig(cfg, watchThin(cfg, w, "Wes"));
            c.watch = true;
            std::string err;
            const bool wesStarted = wes.start(c, err) && wes.waitStarted(5000);
            if (!wesStarted)   // #619: what each side said (the server's log alone does not show why the copy left before Wes started)
                std::fprintf(stderr, "  Wes did not start: status %d, \"%s\" (%s); the copy: status %d, \"%s\", failed %d at frame %u; Ana at frame %u\n",
                             static_cast<int>(wes.status()), wes.message().c_str(), err.c_str(), static_cast<int>(copy->client.status()),
                             copy->client.message().c_str(), static_cast<int>(copy->failed.load()), copy->frame.load(), ana->frame.load());
            CHECK(wesStarted);
            CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "thin=1") == "JOINED WRLD");
            CHECK(tia.client.start(joinerConfig(cfg, worldMatch(t)), err) && tia.client.waitStarted(5000));
            tia.play(tia.client.firstMissing());
            CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
            uint32_t frame = 0;
            std::vector<uint8_t> got;
            CHECK(waitFor([&] { return wes.takeScene(frame, got); }, 5000));
        }
        // the copy leaves the fight (its process ended)
        void copyLeaves()
        {
            drawing.reset();
            copy->client.stop();
        }
        bool thinSeatsRunning() { return wes.status() == MatchClient::Status::Running && tia.client.status() == MatchClient::Status::Running; }
        bool thinSeatsGone() { return wes.status() != MatchClient::Status::Running && tia.client.status() != MatchClient::Status::Running; }
        static ServerConfig configFor(CopyStarts &s, const fs::path &dir, bool restart, int lostMs)
        {
            ServerConfig c = thinPlayerConfig(s);
            c.diagDir = dir.string();
            c.copyRestart = restart;
            if (lostMs > 0)
                c.copyLostMs = lostMs;
            return c;
        }
    };

    // a frame of drawing numbered past `after` reaches `c` within `ms` (the numbers a thin client gets only grow, whichever copy drew
    // the frame), whole (sceneOf's size)
    bool drawsPast(MatchClient &c, uint32_t after, int ms = 10000)
    {
        uint32_t frame = 0;
        std::vector<uint8_t> got;
        return waitFor([&] { return c.takeScene(frame, got) && frame > after; }, ms) && got.size() == sceneOf(frame).size();
    }

    // ServerConfig::copyRestart: when the copy leaves and another can start, the server starts one at once, from a member's state
    // (WOTM_NETJOIN), and the thin seats wait for its drawing (event=sim_restart); once its hashes hold the room's it referees and
    // draws for them again
    TEST(copy_restart_keeps_thin_seats_until_the_new_copy_draws)
    {
        ThinSeatsOnCopy f(true);
        CHECK(waitFor([&] { return f.copy->frame > 200; }, 20000));   // its drawing numbered well past where a new copy's starts
        f.copyLeaves();
        const uint32_t left = f.copy->frame;   // (once it stopped: whatever is drawn past it comes from the new copy)
        const auto env = f.starts.wait(2);
        CHECK(env.count("WOTM_NETJOIN") && env.at("WOTM_NETJOIN") == "1" && env.count("WOTM_THIN_STREAM"));
        CHECK(waitForDiag(f.dir, "event=sim_restart").find("restarts=1") != std::string::npos);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(f.thinSeatsRunning());
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(f.dir, "event=sim_referee").find("event=sim_referee") != std::string::npos);
        // the new copy is told the seats to draw, the thin player's among them (it takes the last copy's place in the watchers)
        const uint32_t tiaSeat = 1u << f.tia.client.localPlayer();
        CHECK(waitFor([&] { return (copy->client.sceneSeats() & tiaSeat) != 0u; }, 5000));
        SceneSender drawing(*copy, true);   // it counts its frames from 1 again
        CHECK(drawsPast(f.wes, left, 1500));   // at once, not once its count passes the last copy's
        CHECK(drawsPast(f.tia.client, left, 1500));
        CHECK(f.thinSeatsRunning() && !f.ana->failed && !copy->failed);
    }

    // without ServerConfig::copyRestart no copy starts again and the thin seats go with the copy
    TEST(copy_restart_off_thin_seats_go_with_the_copy)
    {
        ThinSeatsOnCopy f(false);
        f.copyLeaves();
        CHECK(waitFor([&] { return f.thinSeatsGone(); }, 5000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(f.starts.count() == 1u && readDiagDir(f.dir).find("event=sim_restart") == std::string::npos && !f.ana->failed);
    }

    // a new copy that does not referee within ServerConfig::copyLostMs of the last one leaving takes the thin seats' wait to its end:
    // they go, told why
    TEST(copy_restart_that_never_draws_lets_the_thin_seats_go)
    {
        ThinSeatsOnCopy f(true, 3000);
        f.copyLeaves();
        CHECK(f.starts.wait(2).size() > 0u);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(f.thinSeatsRunning());
        CHECK(waitFor([&] { return f.thinSeatsGone(); }, 10000));
        CHECK(f.wes.message().find("did not come back") != std::string::npos);
        CHECK(f.tia.client.message().find("did not come back") != std::string::npos);
        const uint32_t at = f.ana->frame;
        CHECK(waitFor([&] { return f.ana->frame > at + 60; }, 10000) && !f.ana->failed);
    }

    // a fight's copy starts again Server::kCopyRestarts times at most (a copy that keeps failing is not restarted for ever): past that,
    // the thin seats go with the copy
    TEST(copy_restart_stops_after_its_limit)
    {
        ThinSeatsOnCopy f(true);
        f.copyLeaves();
        std::vector<std::unique_ptr<WorldMember>> copies;
        for (size_t n = 2; n <= static_cast<size_t>(Server::kCopyRestarts) + 1u; ++n)
        {
            const auto env = f.starts.wait(n);
            CHECK(env.size() > 0u);
            if (env.empty())
                return;
            copies.push_back(playCopy(env));
            CHECK(waitFor([&] { return copies.back()->client.status() == MatchClient::Status::Running; }, 5000));
            copies.back()->client.stop();
        }
        CHECK(waitFor([&] { return f.thinSeatsGone(); }, 10000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(f.starts.count() == static_cast<size_t>(Server::kCopyRestarts) + 1u && !f.ana->failed);
    }

    // a copy started again that leaves before it referees is started again too, and the thin seats wait on (their wait counts from the
    // first copy leaving): the third copy draws for them
    TEST(copy_restart_second_copy_lost_before_it_referees_starts_a_third)
    {
        ThinSeatsOnCopy f(true);
        f.copyLeaves();
        const uint32_t left = f.copy->frame;   // (once it stopped: whatever is drawn past it comes from the new copy)
        const auto env2 = f.starts.wait(2);
        CHECK(!env2.empty());   // the second copy started
        if (env2.empty())
            return;
        auto second = playCopy(env2, 0, "cfg", std::chrono::milliseconds(5), p::kWire, [](WorldMember &c) { c.noHashes = true; });
        CHECK(waitFor([&] { return second->client.status() == MatchClient::Status::Running; }, 5000));
        second->client.stop();   // it leaves with no hash: it never refereed
        const auto env = f.starts.wait(3);
        CHECK(!env.empty());   // a third copy started
        CHECK(waitForDiag(f.dir, "event=sim_restart restarts=2").find("restarts=2") != std::string::npos);
        CHECK(readDiagDir(f.dir).find("event=sim_referee") == std::string::npos && f.thinSeatsRunning());
        if (env.empty())
            return;
        auto third = playCopy(env);
        CHECK(waitForDiag(f.dir, "event=sim_referee").find("event=sim_referee") != std::string::npos);
        SceneSender drawing(*third, true);
        CHECK(drawsPast(f.wes, left) && drawsPast(f.tia.client, left));
        CHECK(f.thinSeatsRunning() && !f.ana->failed && !third->failed);
    }

    // a member that joins while the copy starts again gets the fight's state from a member (there is no copy to send it), takes its
    // seat, and the new copy referees and draws for the thin seats after
    TEST(copy_restart_member_joins_while_the_copy_starts_again)
    {
        ThinSeatsOnCopy f(true);
        f.copyLeaves();
        const uint32_t left = f.copy->frame;   // (once it stopped: whatever is drawn past it comes from the new copy)
        const auto env = f.starts.wait(2);
        CHECK(!env.empty());   // the copy started again
        LineSocket b;
        auto bia = startJoiner(f.cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(readDiagDir(f.dir).find("donors=Ana") != std::string::npos && f.thinSeatsRunning());
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(f.dir, "event=sim_referee").find("event=sim_referee") != std::string::npos);
        SceneSender drawing(*copy, true);
        CHECK(drawsPast(f.wes, left) && drawsPast(f.tia.client, left));
        CHECK(f.thinSeatsRunning() && !f.ana->failed && !bia->failed && !copy->failed);
    }

    // a member that leaves while the copy starts again changes nothing for the others: the new copy takes its state from the member
    // left, referees, and draws for the thin seats
    TEST(copy_restart_member_leaves_while_the_copy_starts_again)
    {
        ThinSeatsOnCopy f(true);
        LineSocket b;
        auto bia = startJoiner(f.cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        f.copyLeaves();
        const uint32_t left = f.copy->frame;   // (once it stopped: whatever is drawn past it comes from the new copy)
        const auto env = f.starts.wait(2);
        CHECK(!env.empty());   // the copy started again
        bia->client.stop();   // Bia leaves meanwhile
        CHECK(waitForDiag(f.dir, "event=left player=Bia").find("player=Bia") != std::string::npos);
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(f.dir, "event=sim_referee").find("event=sim_referee") != std::string::npos);
        SceneSender drawing(*copy, true);
        CHECK(drawsPast(f.wes, left) && drawsPast(f.tia.client, left));
        CHECK(f.thinSeatsRunning() && !f.ana->failed && !copy->failed);
    }

#ifndef _WIN32   // (the copy host's stand-in runs /bin/sh)
    // with the copy on a copy host, a host that went away cannot start another: no restart, and the fight goes on without a copy
    TEST(copy_restart_needs_a_copy_host)
    {
        const fs::path dir = tempDir("copyrestarthost");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.copyRestart = true;
        RunningServer rs(cfg);
        auto host = std::make_unique<RunningCopyHost>(copyHostConfig(cfg, dir, kHostedCopyScript));
        CHECK(waitFor([&] { return host->connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(hostedCopyEnv(dir).size() > 0u);
        host.reset();
        CHECK(waitForDiag(dir / "diag", "event=sim_gone").size() > 0u);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(readDiagDir(dir / "diag").find("event=sim_restart") == std::string::npos);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // a copy started again whose process ends before it connects (it never was the referee) is out too: a third one starts at once,
    // not once the second's seat times out (joinTimeoutMs)
    TEST(copy_restart_second_copy_that_ends_before_connecting_starts_a_third)
    {
        const fs::path dir = tempDir("copyrestartexit");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.copyRestart = true;
        RunningServer rs(cfg);
        // the n-th copy writes env<n>.txt and runs until SIGTERM; the second ends at once, before it connects
        RunningCopyHost host(copyHostConfig(cfg, dir,
                                            "n=$(($(cat n.txt 2>/dev/null || echo 0) + 1)); echo $n > n.txt\n[ $n = 2 ] && exit 3\n"
                                            "env > env.tmp && mv env.tmp env$n.txt\ntrap 'exit 0' TERM\nwhile :; do sleep 0.05; done\n"));
        CHECK(waitFor([&] { return host.connected.load(); }));
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] { return fs::exists(dir / "env1.txt"); }, 10000));
        if (!fs::exists(dir / "env1.txt"))   // (no first copy: nothing to rename, and the checks above failed already)
            return;
        fs::rename(dir / "env1.txt", dir / "env.txt");
        auto copy = playCopy(hostedCopyEnv(dir));
        CHECK(waitFor([&] { return copy->frame > 30; }, 10000));
        copy->client.stop();   // the first copy leaves
        CHECK(waitForDiag(dir / "diag", "event=sim_exit status=3").size() > 0u);   // the second ended
        CHECK(waitFor([&] { return fs::exists(dir / "env3.txt"); }, 5000));
        CHECK(readDiagDir(dir / "diag").find("event=sim_restart restarts=2") != std::string::npos);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }
#endif

    // once its game holds the sealed frames, the stream-first joiner says so (MatchClient::promote) and runs the game in its seat (no
    // leave, no takeover); until its hashes have matched the room's (kJoinerChecks after its takeover), as any joiner's, it is checked,
    // not counted: a state that differs is refused
    TEST(stream_first_joiner_promoted_is_checked_like_a_joiner)
    {
        StreamFirstJoin j;
        const uint32_t at = j.ahead();
        j.tia.client.promote(at);
        j.tia.client.sendHash(at, j.copy->hashOf(at) + 1u);   // a state that differs from the room's
        CHECK(waitFor([&] { return j.tia.client.status() == MatchClient::Status::Rejected; }, 10000));
        CHECK(j.tia.client.message().find("differs") != std::string::npos && !j.ana->failed && !j.copy->failed);
    }

    // a promoted joiner whose hashes matched the room's is a member like the others: its hashes join the quorum, so one the copy and Ana
    // disagree with takes it out as any member's would (a thin seat's are ignored)
    TEST(stream_first_joiner_checked_votes_as_a_member)
    {
        StreamFirstJoin j;
        const uint32_t at = j.ahead();
        j.tia.client.promote(at);
        const uint32_t checks = at + 4u * WorldMember::kHashEvery;
        for (uint32_t f = at; f < checks; f += WorldMember::kHashEvery)   // the room's own: checked, then a member
            j.tia.client.sendHash(f, j.copy->hashOf(f));
        // the room judged them
        CHECK(waitProgressing([&] { return j.copy->frame > checks + WorldMember::kHashEvery; },
                              [&] { return j.copy->frame.load(); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const uint32_t wrong = j.ahead();
        for (uint32_t f = checks; f < wrong; f += WorldMember::kHashEvery)   // a member's every hash, then one that differs
            j.tia.client.sendHash(f, j.copy->hashOf(f));
        j.tia.client.sendHash(wrong, j.copy->hashOf(wrong) + 1u);
        CHECK(waitFor([&] { return j.tia.client.status() == MatchClient::Status::Desynced; }, 15000));   // outvoted
        CHECK(j.tia.client.localPlayer() == static_cast<int>(j.seat) && j.takeover != MatchClient::kNoFrame && !j.ana->failed && !j.copy->failed);
    }

    // waitProgressing waits for a condition as long as what leads to it keeps moving, past a budget a slow machine would miss, and gives
    // up on one that stopped moving (a counter at 4 ms a step needs 2.4 s for 600 steps: past a 1.5 s budget, with no 1 s pause)
    TEST(wait_progressing_waits_while_it_moves_and_not_once_stuck)
    {
        std::atomic<int> n{0};
        std::atomic<bool> stop{false};
        std::thread steps([&] {
            while (!stop && n < 600)
            {
                ++n;
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
        });
        CHECK(waitProgressing([&] { return n >= 600; }, [&] { return n.load(); }, 1000, 60000));
        stop = true;
        steps.join();
        // stuck: gives up after 300 ms of the time this process runs, as the helper counts it (a stall of the machine is not counted)
        const int64_t t0 = StallClock::get().runMs();
        CHECK(!waitProgressing([&] { return n > 600; }, [&] { return n.load(); }, 300, 60000));
        const int64_t took = StallClock::get().runMs() - t0;
        CHECK(took >= 250 && took < 5000);
        CHECK(!waitProgressing([&] { return false; }, [&] { return static_cast<int>(StallClock::nowMs()); }, 1000, 300));   // the cap
    }

    // the process's run time, read at one instant, never steps back and grows as the process runs
    TEST(stall_clock_run_time_never_steps_back)
    {
        int64_t last = StallClock::get().runMs();
        bool back = false;
        for (int i = 0; i < 20000; ++i)
        {
            const int64_t now = StallClock::get().runMs();
            back = back || now < last;
            last = now;
        }
        const int64_t t0 = StallClock::get().runMs();
        CHECK(!back && waitFor([&] { return StallClock::get().runMs() - t0 >= 40; }, 5000));
        // the stalled part of a gap between two wakes grows with the gap a millisecond at a time, with no jump where a gap starts to
        // count: a jump there would set the run time back by as much while a stall goes on
        bool jumps = false;
        for (int64_t gap = 0; gap < 2000; ++gap)
            jumps = jumps || StallClock::stalledPart(gap + 1) - StallClock::stalledPart(gap) > 1;
        CHECK(!jumps && StallClock::stalledPart(StallClock::kLateMs) == 0 && StallClock::stalledPart(1000) > 0);
    }

    // a wait whose condition came true while it was deciding to give up (here as its progress is read, past a deadline of 0) succeeds,
    // as waitFor does
    TEST(wait_progressing_that_runs_out_as_its_condition_comes_true_succeeds)
    {
        bool done = false;
        int reads = 0;
        CHECK(waitProgressing([&] { return done; }, [&] { return ++reads > 1 ? (done = true, 0) : 0; }, 0, 0));
    }

    // a promotion that names a frame well behind the frames sealed (more than Server::kReadyCheckedLag) is ignored too: the seat stays
    // a thin player's
    TEST(stream_first_joiner_stale_promote_is_ignored)
    {
        StreamFirstJoin j;
        j.tia.client.promote(static_cast<uint32_t>(j.copy->frame) - 200u);
        const uint32_t at = j.ahead();
        j.tia.client.sendHash(at, j.copy->hashOf(at) + 1u);
        CHECK(waitProgressing([&] { return j.copy->frame > at + 2u * WorldMember::kHashEvery; }, [&] { return j.copy->frame.load(); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(j.tia.client.status() == MatchClient::Status::Running && !j.ana->failed && !j.copy->failed);
    }

    // only hashes of frames at or past its promotion check a promoted joiner: the room's hashes of frames before it (which a client
    // could have kept) do not make it a member, so a differing one after still refuses it as a joiner rather than counting as a vote
    TEST(stream_first_joiner_is_checked_from_its_promotion_on)
    {
        StreamFirstJoin j;
        // hash frames after its takeover
        CHECK(waitProgressing([&] { return j.copy->frame > j.takeover + 4u * WorldMember::kHashEvery; },
                              [&] { return j.copy->frame.load(); }));
        const uint32_t now = static_cast<uint32_t>(j.copy->frame);
        const uint32_t old = (j.takeover / WorldMember::kHashEvery + 1u) * WorldMember::kHashEvery;   // after its takeover
        CHECK(old + 2u * WorldMember::kHashEvery < now);
        const uint32_t at = j.ahead();
        j.tia.client.promote(at);
        for (uint32_t f = old; f < now; f += WorldMember::kHashEvery)   // before its promotion: no check
            j.tia.client.sendHash(f, j.copy->hashOf(f));
        j.tia.client.sendHash(at, j.copy->hashOf(at) + 1u);
        CHECK(waitFor([&] { return j.tia.client.status() == MatchClient::Status::Rejected; }, 10000));
        CHECK(!j.ana->failed && !j.copy->failed);
    }

    // a promotion that names a frame far past the frames sealed (Server::kHashAheadMax) is ignored: the seat stays a thin player's, still
    // to be promoted, and a promotion at the sealed frames then checks it as any
    TEST(stream_first_joiner_promote_far_ahead_is_ignored)
    {
        StreamFirstJoin j;
        j.tia.client.promote(static_cast<uint32_t>(j.copy->frame) + 4000u);
        const uint32_t ignored = j.ahead();
        j.tia.client.sendHash(ignored, j.copy->hashOf(ignored) + 1u);   // still a thin seat's: counts for nothing
        CHECK(waitProgressing([&] { return j.copy->frame > ignored + 2u * WorldMember::kHashEvery; },
                              [&] { return j.copy->frame.load(); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(j.tia.client.status() == MatchClient::Status::Running);
        const uint32_t at = j.ahead();
        j.tia.client.promote(at);
        j.tia.client.sendHash(at, j.copy->hashOf(at) + 1u);
        CHECK(waitFor([&] { return j.tia.client.status() == MatchClient::Status::Rejected; }, 10000));
        CHECK(!j.ana->failed && !j.copy->failed);
    }

    // Stream-first promotion gate (wotm_promote.hpp): must hold within the window of sealed frames at >= 95% pace for 2 s
    TEST(promote_watch_holds_for_two_seconds_at_pace_30hz_and_60hz)
    {
        wotm_net::PromoteWatch w30;
        const double ms30 = 1000.0 / 30.0;
        bool promoted = false;
        for (uint32_t i = 0; i < 60u; ++i)
            promoted = promoted || w30.update(500u + i, 501u + i, 0u, i * ms30, ms30);
        CHECK(!promoted);   // 59 intervals = 1966.7 ms < 2000 ms
        CHECK(w30.update(560u, 561u, 0u, 60.0 * ms30, ms30));

        wotm_net::PromoteWatch w60;
        const double ms60 = 1000.0 / 60.0;
        promoted = false;
        for (uint32_t i = 0; i < 120u; ++i)
            promoted = promoted || w60.update(200u + i, 201u + i, 0u, i * ms60, ms60);
        CHECK(!promoted);
        CHECK(w60.update(320u, 321u, 0u, 120.0 * ms60, ms60));
    }

    TEST(promote_watch_rejects_pace_below_95_percent)
    {
        wotm_net::PromoteWatch w;
        const double frameMs = 1000.0 / 30.0;
        // 56 frames in 2000 ms is 93.3% (< 95%), even though sealed stays within kMaxBehind
        const double slowStep = 2000.0 / 56.0;
        bool promoted = false;
        for (uint32_t i = 0; i <= 112u; ++i)
            promoted = promoted || w.update(500u + i, 501u + i, 0u, i * slowStep, frameMs);
        CHECK(!promoted);

        // 57 frames in 2000 ms is exactly 95.0%: accepted
        wotm_net::PromoteWatch w95;
        const double edgeStep = 2000.0 / 57.0;
        for (uint32_t i = 0; i < 57u; ++i)
            CHECK(!w95.update(500u + i, 501u + i, 0u, i * edgeStep, frameMs));
        CHECK(w95.update(557u, 558u, 0u, 2000.0, frameMs));
    }

    TEST(promote_watch_resets_when_falling_behind_sealed_frames)
    {
        wotm_net::PromoteWatch w;
        const double frameMs = 1000.0 / 30.0;
        for (uint32_t i = 0; i < 45u; ++i)   // 1.5 s at pace
            CHECK(!w.update(500u + i, 501u + i, 0u, i * frameMs, frameMs));
        CHECK(w.holding());
        // falls 5 frames behind sealed (> kMaxBehind = 4): resets
        CHECK(!w.update(545u, 550u, 0u, 45.0 * frameMs, frameMs));
        CHECK(!w.holding());
        // back in window: must hold a full fresh 2 s (not just the remaining 0.5 s)
        for (uint32_t i = 0; i < 60u; ++i)
            CHECK(!w.update(550u + i, 551u + i, 0u, (46.0 + i) * frameMs, frameMs));
        CHECK(w.update(610u, 611u, 0u, 106.0 * frameMs, frameMs));
    }

    TEST(promote_watch_allows_rollback_window_ahead_and_rejects_too_far_ahead)
    {
        wotm_net::PromoteWatch w;
        const double frameMs = 1000.0 / 30.0;
        CHECK(!wotm_net::PromoteWatch::inWindow(0u, 0u, 0u));
        // rollback window 3: running 3 frames ahead of sealed is valid
        for (uint32_t i = 0; i < 60u; ++i)
            CHECK(!w.update(503u + i, 500u + i, 3u, i * frameMs, frameMs));
        CHECK(w.update(563u, 560u, 3u, 60.0 * frameMs, frameMs));
        // past sealed + window + kMaxAheadSlack: resets
        CHECK(!w.update(566u, 560u, 3u, 61.0 * frameMs, frameMs));
        CHECK(!w.holding());
    }

    TEST(promote_watch_recovers_after_early_slow_stretch_via_sliding_window)
    {
        wotm_net::PromoteWatch w;
        const double frameMs = 1000.0 / 30.0;
        double t = 0.0;
        uint32_t f = 500u;
        // first 500 ms runs slowly (10 frames = 66% pace), staying within kMaxBehind
        for (uint32_t i = 0; i < 10u; ++i, t += 50.0, ++f)
            CHECK(!w.update(f, f + 1u, 0u, t, frameMs));
        // next 1500 ms at full pace (45 frames): at t = 2000 ms total is 55/60 = 91.7%, still false
        for (uint32_t i = 0; i < 45u; ++i, t += frameMs, ++f)
            CHECK(!w.update(f, f + 1u, 0u, t, frameMs));
        // 15 more frames (500 ms more at full pace): trailing 2 s window [500, 2500] has 60 frames = 100%, promotes
        bool promoted = false;
        for (uint32_t i = 0; i < 16u && !promoted; ++i, t += frameMs, ++f)
            promoted = w.update(f, f + 1u, 0u, t, frameMs);
        CHECK(promoted);
    }

    TEST(promote_watch_resets_on_frame_rewind)
    {
        wotm_net::PromoteWatch w;
        const double frameMs = 1000.0 / 30.0;
        for (uint32_t i = 0; i < 55u; ++i)
            CHECK(!w.update(500u + i, 501u + i, 0u, i * frameMs, frameMs));
        // rewind (e.g. restore): resets hold from that boundary
        CHECK(!w.update(550u, 551u, 0u, 55.0 * frameMs, frameMs));
        for (uint32_t i = 1u; i < 60u; ++i)
            CHECK(!w.update(550u + i, 551u + i, 0u, (55.0 + i) * frameMs, frameMs));
        CHECK(w.update(610u, 611u, 0u, 115.0 * frameMs, frameMs));
    }

    // Stream-first joiner receives ThinStart (which calls inputs_.startAt(from)) before its game reaches FirstFrame: frames 0..delay-1
    // must still return botInput() for bot seats so g_firstFrame matches the copy's baseline byte-for-byte
    TEST(stream_first_input_timeline_keeps_initial_bot_inputs_after_start_at)
    {
        const std::vector<bool> bots = {false, false, false, false, true, true, true, true};
        wotm_net::InputTimeline tl(8, 3u, bots);
        CHECK(tl.get(4, 0u) == PadState::botInput());
        CHECK(tl.get(0, 0u) == PadState{});
        tl.startAt(500u);
        CHECK(tl.has(4, 0u) && tl.get(4, 0u) == PadState::botInput());
        CHECK(tl.has(7, 2u) && tl.get(7, 2u) == PadState::botInput());
        CHECK(tl.has(0, 0u) && tl.get(0, 0u) == PadState{});
        CHECK(tl.get(4, 10u) == PadState{});   // past initial neutral delay frames: discarded frames stay neutral
    }

    // Stream-first joiner starts with thin=false (so pushSample never discards inputs needed for catch-up even if the state takes > 256
    // frames to arrive), and setThin(true) enables thin discarding if it falls back to staying on the stream
    TEST(stream_first_client_keeps_inputs_until_set_thin)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 300; }, 15000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        ClientConfig tc = joinerConfig(cfg, match);
        tc.thin = false;   // stream-first game runs catch-up: keep inputs from ThinStart until restored()
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(tc, err) && waitStartedRunning(tia.client, 5000));
        const uint32_t start = thinStartOf(tia.client);   // its ThinStart
        tia.play(start);
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        // wait > 280 sealed frames past start while thin sampling runs every frame
        CHECK(waitFor([&] { return tia.client.firstMissing() > start + 280u; }, 15000));
        // inputs from `start` are still retained (not discarded at firstMissing - 256)
        const std::vector<PadState> ran = copy->inputsOf(start);
        CHECK(!ran.empty() && tia.client.input(0, start) == ran.at(0));
        // falling back to thin via setThin(true) discards old inputs on the next sample
        tia.client.setThin(true);
        const uint32_t before = tia.client.firstMissing();
        CHECK(waitFor([&] { return tia.client.firstMissing() > before + 5u; }, 5000));
        CHECK(tia.client.input(0, start) == PadState{});   // discarded after setThin(true)
        CHECK(!ana->failed && !copy->failed);
    }

    TEST(thin_mode_flag_off_keeps_plain_thin_unhidden)
    {
        using TM = wotm_net::ThinMode;
        // WOTM_STREAMFIRST off: plain thin spectators and players are never hidden from boot, during watch, or after watch
        CHECK(!TM::streamFirstHidden(false, false, false));
        CHECK(!TM::streamFirstHidden(false, true, false));
        CHECK(!TM::streamFirstHidden(false, true, true));
        CHECK(TM::thinActive(true, false, false));
        CHECK(!TM::thinActive(false, false, false));
        // WOTM_STREAMFIRST on (joiner): not hidden during boot/load; hidden only between Begin and End/Stay exit
        CHECK(!TM::streamFirstHidden(true, false, false));
        CHECK(TM::streamFirstHidden(true, true, false));
        CHECK(!TM::streamFirstHidden(true, false, true));
        CHECK(!TM::streamFirstHidden(true, true, true));
        CHECK(!TM::thinActive(true, false, true));
        // Demoted member (thin=false, enabled=true): thinActive + streamFirstHidden both true while demoted, false after re-promote
        CHECK(!TM::thinActive(false, false, false) && !TM::streamFirstHidden(true, false, false));
        CHECK(TM::thinActive(false, true, false) && TM::streamFirstHidden(true, true, false));
        CHECK(!TM::thinActive(false, false, true) && !TM::streamFirstHidden(true, false, true));
        // Second demotion (streamStarted=true, promoted=false again)
        CHECK(TM::thinActive(false, true, false) && TM::streamFirstHidden(true, true, false));
    }

    // a thin client says it is reconnecting once the server's drawing has stopped for SceneGapWatch::kReconnectingMs (never before its
    // first frame: the level is still loading), and stops saying so at the next frame
    TEST(scene_gap_watch_says_reconnecting_after_a_gap_until_the_next_frame)
    {
        using G = wotm_net::SceneGapWatch;
        G g;
        CHECK(!g.reconnecting(0.0) && !g.reconnecting(60000.0));
        g.frame(1000.0);
        CHECK(!g.reconnecting(1000.0 + G::kReconnectingMs - 1.0));
        CHECK(g.reconnecting(1000.0 + G::kReconnectingMs));
        CHECK(g.reconnecting(30000.0));
        g.frame(30000.0);
        CHECK(!g.reconnecting(30000.0) && !g.reconnecting(30000.0 + G::kReconnectingMs - 1.0));
    }

    // the "Reconnecting" line (ReconnectingLine): shown and said once while the drawing is stopped, gone at the next frame; the watchdog
    // held only while the game is stopped, also when it stops with the line already up (a stream-first game that falls back to staying
    // on the stream, #568 review); at the match's end the line and the hold go without saying the drawing came back
    TEST(reconnecting_line_holds_the_watchdog_whenever_the_game_is_stopped)
    {
        using L = wotm_net::ReconnectingLine;
        L plain;
        L::Change c = plain.say(true, true);
        CHECK(c.show && c.hold && c.saidStopped && plain.shown() && plain.held());
        c = plain.say(true, true);
        CHECK(!c.show && !c.hold && !c.saidStopped);   // said once
        c = plain.say(false, true);
        CHECK(c.hide && c.release && c.saidBack && !plain.shown() && !plain.held());

        L hidden;   // a stream-first game running hidden: its own frames count for the watchdog
        c = hidden.say(true, false);
        CHECK(c.show && !c.hold && !hidden.held());
        c = hidden.say(true, true);   // it falls back to staying on the stream: its game stops, the line already up
        CHECK(c.hold && !c.show && !c.saidStopped && hidden.held());
        // its game runs again with the drawing still away (wotmThinWaitFor leaves at its limit, wotmThinStep goes on): the hold goes, so
        // a real hang of the running game is not hidden; the line stays (#608 review)
        c = hidden.say(true, false);
        CHECK(c.release && !c.hide && !c.saidBack && hidden.shown() && !hidden.held());

        L ended;
        ended.say(true, true);
        c = ended.end();   // the match is over while the drawing was still away
        CHECK(c.hide && c.release && !c.saidBack && !ended.shown() && !ended.held());
        c = ended.end();
        CHECK(!c.hide && !c.release);
    }

    TEST(state_wait_watch_resets_on_progress_and_times_out_on_stall)
    {
        wotm_net::StateWaitWatch w;
        w.reset(0.0, 0u);
        // Slow link making steady progress past 25 s never times out
        CHECK(!w.timedOut(10000.0, 100000u));
        CHECK(!w.timedOut(20000.0, 200000u));
        CHECK(!w.timedOut(30000.0, 300000u));
        CHECK(!w.timedOut(40000.0, 400000u));
        // Stall with no further bytes: holds through kStallMs, times out right after
        CHECK(!w.timedOut(40000.0 + wotm_net::StateWaitWatch::kStallMs, 400000u));
        CHECK(w.timedOut(40000.0 + wotm_net::StateWaitWatch::kStallMs + 1.0, 400000u));

        // Hard cap bounds an infinitely trickling transfer
        w.reset(0.0, 0u);
        CHECK(!w.timedOut(wotm_net::StateWaitWatch::kHardMaxMs, 1000u));
        CHECK(w.timedOut(wotm_net::StateWaitWatch::kHardMaxMs + 1.0, 2000u));
    }

    TEST(demote_watch_tracks_new_demotions_and_for_good)
    {
        using DW = wotm_net::DemoteWatch;
        DW d;
        CHECK(d.poll(MatchClient::kNoFrame, false) == DW::Event::None);
        // First demotion: catch up hidden and re-promote when able
        CHECK(d.poll(500u, false) == DW::Event::CatchUp);
        CHECK(d.poll(500u, false) == DW::Event::None);   // same demote frame is not re-triggered
        // Second demotion within 30 s (stays=1): stay on stream for rest of fight
        CHECK(d.poll(800u, true) == DW::Event::StayThin);
        CHECK(d.poll(800u, true) == DW::Event::None);
        // Reset restores clean initial state
        d.reset();
        CHECK(d.poll(800u, false) == DW::Event::CatchUp);
    }

    TEST(frame_spin_schedule_parses_constant_and_frame_windows)
    {
        using FS = wotm_net::FrameSpinSchedule;
        CHECK(FS::parse(nullptr).msFor(100u) == 0.0);
        CHECK(FS::parse("").msFor(100u) == 0.0);
        // Constant ms (backwards-compatible WOTM_FRAMESPIN=50)
        const FS c = FS::parse("50");
        CHECK(std::abs(c.msFor(0u) - 50.0) < 1e-9 && std::abs(c.msFor(9999u) - 50.0) < 1e-9);
        // Windowed ms (WOTM_FRAMESPIN=50@350-470,60@750-870)
        const FS w = FS::parse("50@350-470,60@750-870");
        CHECK(w.msFor(349u) == 0.0);
        CHECK(std::abs(w.msFor(350u) - 50.0) < 1e-9);
        CHECK(std::abs(w.msFor(470u) - 50.0) < 1e-9);
        CHECK(w.msFor(471u) == 0.0);
        CHECK(w.msFor(749u) == 0.0);
        CHECK(std::abs(w.msFor(750u) - 60.0) < 1e-9);
        CHECK(std::abs(w.msFor(870u) - 60.0) < 1e-9);
        CHECK(w.msFor(871u) == 0.0);
    }

    TEST(match_client_snapshot_bytes_received_tracks_progress)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        copy->state.assign(60000u, 0x5Au);
        CHECK(waitFor([&] { return ana->frame > 100; }, 15000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        ClientConfig tc = joinerConfig(cfg, match);
        tc.thin = false;
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(tc, err) && waitStartedRunning(tia.client, 5000));
        CHECK(tia.client.snapshotBytesReceived() == 0u);
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(waitFor([&] { return tia.client.snapshot(got, from); }, 10000));
        CHECK(got == copy->state);
        CHECK(tia.client.snapshotBytesReceived() >= wotm_net::statezip::pack(copy->state).size());   // the bytes over its line: packed
        CHECK(!ana->failed && !copy->failed);
    }

    TEST(demote_catchup_gate_gives_up_fast_when_gap_does_not_shrink)
    {
        static_assert(wotm_net::DemoteCatchUpGate::kGiveUpMs <= 3000.0);
        wotm_net::DemoteCatchUpGate g;
        g.reset(1000.0, 200u);
        // Persistently slow device: gap never shrinks below initial 200 -> gives up by 3 s absolute (not 15 s)
        CHECK(!g.stalled(1000.0 + 2000.0, 215u));
        CHECK(!g.stalled(1000.0 + 2500.0, 240u));
        CHECK(g.stalled(1000.0 + 2501.0, 241u));
        CHECK(g.stalled(1000.0 + 3000.0, 241u));

        // Transient hitch: gap grows for 1 s, then shrinks below initial 200 -> resets stall clock and keeps catching up
        g.reset(0.0, 200u);
        CHECK(!g.stalled(1000.0, 220u));
        CHECK(!g.stalled(1500.0, 195u));   // improved below 200: stall clock resets to 1500 ms
        CHECK(!g.stalled(3500.0, 195u));   // 2000 ms since last improvement (< 2500 ms)
        CHECK(!g.stalled(3900.0, 150u));   // improved again
        CHECK(!g.stalled(5000.0, 50u));
    }

    TEST(demote_retry_watch_retries_every_30s_and_respects_for_good_and_cap)
    {
        wotm_net::DemoteRetryWatch r;
        CHECK(wotm_net::DemoteRetryWatch::kRetryWaitMs == 30000.0);
        CHECK(r.retries() == 0u);
        CHECK(!r.canRetry(true));    // stays=1 (demotedForGood): never retry
        CHECK(r.canRetry(false));
        for (unsigned i = 0; i < wotm_net::DemoteRetryWatch::kMaxRetries; ++i)
        {
            CHECK(r.canRetry(false));
            r.recordRetry();
        }
        CHECK(r.retries() == wotm_net::DemoteRetryWatch::kMaxRetries);
        CHECK(!r.canRetry(false));   // cap reached: stay thin permanently
        r.reset();
        CHECK(r.retries() == 0u && r.canRetry(false));
    }

    // With cfg.dropPromote (test-only), the server ignores Promote and keeps streaming scenes; exercises the shared runtime
    // PromoteRetry::step path with real wall-clock elapsed time until Exhausted falls back to thin mode.
    TEST(stream_first_drop_promote_runtime_step_exhausts_and_stays_thin)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.dropPromote = true;
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 100; }, 15000));
        // Copy sends scene frames for followed seats
        std::atomic<bool> stopScenes{false};
        std::thread sceneSender([&] {
            std::vector<uint8_t> payload(64, 0x33);
            uint32_t last = 0;
            while (!stopScenes)
            {
                const uint32_t f = static_cast<uint32_t>(copy->frame);
                if (f > last)
                {
                    last = f;
                    const uint32_t seats = copy->client.sceneSeats();
                    for (uint8_t s = 0; s < 8; ++s)
                        if (s == 0 || ((seats >> s) & 1u))
                            copy->client.sendScene(f, payload, s);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
        });
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
        tia.play(tia.client.firstMissing());
        CHECK(waitFor([&] { return tia.client.sceneStats().frames >= 2u; }, 5000));
        const auto t0 = std::chrono::steady_clock::now();
        tia.client.promote(static_cast<uint32_t>(copy->frame));
        wotm_net::PromoteRetry retry;
        retry.arm(0.0);
        unsigned resends = 0;
        bool exhausted = false;
        const auto deadline = t0 + std::chrono::seconds(12);
        while (!exhausted && std::chrono::steady_clock::now() < deadline)
        {
            const double elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            const auto act = retry.step(tia.client, static_cast<uint32_t>(copy->frame), elapsedMs);
            if (act == wotm_net::PromoteRetry::Action::Resend)
                ++resends;
            else if (act == wotm_net::PromoteRetry::Action::Exhausted)
            {
                tia.client.setThin(true);
                exhausted = true;
            }
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const uint32_t scenesAtExhaust = tia.client.sceneStats().frames;
        CHECK(waitFor([&] { return tia.client.sceneStats().frames > scenesAtExhaust; }, 3000));
        stopScenes = true;
        sceneSender.join();
        CHECK(resends == wotm_net::PromoteRetry::kMaxRetries && exhausted && !retry.active());
        CHECK(tia.client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // Demoted member retrying promotion after a pause asks the copy for a fresh state (requestPromoteState / Promote{kNoFrame})
    // instead of resuming 30 s+ behind, restores it near live, and promotes back cleanly.
    TEST(demoted_member_promote_retry_requests_fresh_state_from_copy)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.clockBehindMs = 800;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
        WorldMember *ana = members[0].get(), *bia = members[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));

        // Stall Bia's hashes/proposals so the server demotes her instead of taking her out
        bia->pace = std::chrono::milliseconds(120);
        CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 15000));
        CHECK(!bia->client.demotedForGood());

        // Let the fight advance well past Bia's paused frame, then request a fresh state from the copy
        const uint32_t beforeAsk = static_cast<uint32_t>(copy->frame);
        CHECK(waitFor([&] { return copy->frame > beforeAsk + 60u; }, 10000));
        const uint32_t askedAfter = static_cast<uint32_t>(copy->frame);
        bia->pace = std::chrono::milliseconds(5);
        bia->client.requestPromoteState();
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(waitFor([&] { return bia->client.snapshot(got, from); }, 15000));
        CHECK(from >= askedAfter && got == copy->state);
        bia->client.restored(from);
        bia->client.promote(static_cast<uint32_t>(copy->frame));
        CHECK(waitFor([&] { return copy->frame > from + 90u; }, 10000));
        CHECK(bia->client.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // Promote{kNoFrame} must be refused for never-demoted stream-first joiners, rate-limited per demoted seat (~25 s),
    // and capped at kMaxPromoteStateRetries (10) per demotion.
    TEST(promote_state_request_refuses_never_demoted_joiner_flood_and_cap)
    {
        // Part A + B: never-demoted stream-first joiner is ignored, and a demoted member's second request within the 25 s cooldown is ignored
        {
            CopyStarts starts;
            ServerConfig cfg = thinPlayerConfig(starts);
            cfg.clockGraceMs = 0;
            cfg.clockBehindMs = 800;
            RunningServer rs(cfg);
            std::vector<std::unique_ptr<LineSocket>> lines;
            auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
            WorldMember *ana = members[0].get(), *bia = members[1].get();
            auto copy = playCopy(starts.wait());
            CHECK(waitFor([&] { return copy->frame > 60; }, 15000));

            // Never-demoted stream-first joiner gets initial state (answered == 1), then floods requestPromoteState(): must be ignored
            LineSocket t;
            CHECK(joinWorld(t, cfg.port, "Tia", 4, "b1", "promote=1") == "JOINED WRLD");
            const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
            ThinPlayer tia;
            std::string err;
            CHECK(tia.client.start(joinerConfig(cfg, match), err) && waitStartedRunning(tia.client, 5000));
            tia.play(tia.client.firstMissing());
            std::vector<uint8_t> got;
            uint32_t from = 0;
            CHECK(waitFor([&] { return tia.client.snapshot(got, from); }, 15000));
            const int afterJoin = copy->answered.load();
            tia.client.requestPromoteState();
            tia.client.requestPromoteState();
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            CHECK(copy->answered.load() == afterJoin);
            CHECK(!tia.client.snapshot(got, from));

            // Demote Bia, let her ask once (accepted -> answered + 1), then immediately ask again within 25 s cooldown (must be ignored)
            bia->pace = std::chrono::milliseconds(120);
            CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 15000));
            bia->pace = std::chrono::milliseconds(5);
            bia->client.requestPromoteState();
            CHECK(waitFor([&] { return bia->client.snapshot(got, from); }, 15000));
            const int afterFirst = copy->answered.load();
            CHECK(afterFirst == afterJoin + 1);
            bia->client.requestPromoteState();
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            CHECK(copy->answered.load() == afterFirst);
            CHECK(!bia->client.snapshot(got, from));
            CHECK(!ana->failed && !copy->failed);
        }

        // Part C: capped at kMaxPromoteStateRetries (10) per demotion
        {
            CopyStarts starts;
            ServerConfig cfg = thinPlayerConfig(starts);
            cfg.clockGraceMs = 0;
            cfg.clockBehindMs = 800;
            cfg.promoteStateCooldownMs = 10;
            RunningServer rs(cfg);
            std::vector<std::unique_ptr<LineSocket>> lines;
            auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
            WorldMember *ana = members[0].get(), *bia = members[1].get();
            auto copy = playCopy(starts.wait());
            CHECK(waitFor([&] { return copy->frame > 60; }, 15000));

            bia->pace = std::chrono::milliseconds(120);
            CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 15000));
            bia->pace = std::chrono::milliseconds(5);
            for (unsigned i = 0; i < wotm_net::DemoteRetryWatch::kMaxRetries; ++i)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                bia->client.requestPromoteState();
                std::vector<uint8_t> got;
                uint32_t from = 0;
                CHECK(waitFor([&] { return bia->client.snapshot(got, from); }, 10000));
            }
            const int atCap = copy->answered.load();
            CHECK(atCap == static_cast<int>(wotm_net::DemoteRetryWatch::kMaxRetries));
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            bia->client.requestPromoteState();
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            std::vector<uint8_t> got;
            uint32_t from = 0;
            CHECK(copy->answered.load() == atCap && !bia->client.snapshot(got, from));
            CHECK(!ana->failed && !copy->failed);
        }
    }

    // a demoted member's fresh-state request made while another joiner's state is on its way shares that transfer: the copy is asked
    // once, the joiner's download is not started over, and both get the state of the same frame
    TEST(promote_state_request_shares_the_transfer_in_flight)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.clockGraceMs = 0;
        cfg.clockBehindMs = 800;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
        WorldMember *ana = members[0].get(), *bia = members[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        bia->pace = std::chrono::milliseconds(120);
        CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 15000));
        bia->pace = std::chrono::milliseconds(5);
        copy->answerDelay = std::chrono::milliseconds(2000);   // a slow upload: the joiner's transfer stays in flight for two seconds
        const int before = copy->answered.load();
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return copy->answered.load() == before + 1; }, 15000));   // the copy saved the state asked for Cy
        bia->client.requestPromoteState();   // while it is on its way
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(waitFor([&] { return bia->client.snapshot(got, from); }, 15000));
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        CHECK(copy->answered.load() == before + 1);   // one ask for both
        CHECK(from == copy->snapshotFrame.load() && got == copy->state);
        CHECK(!ana->failed && !copy->failed && !cy->failed);
    }

    // a demoted member's fresh-state request whose transfer fails (no donor sends it) is dropped with it: the seat keeps its own state,
    // so the next joiner's transfer is not sent to it too (its game already gave up waiting and stays on the stream)
    TEST(promote_state_request_whose_transfer_fails_is_not_sent_the_next_one)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.clockGraceMs = 0;
        cfg.clockBehindMs = 800;
        cfg.snapshotTimeoutMs = 800;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1"});
        WorldMember *ana = members[0].get(), *bia = members[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));
        bia->pace = std::chrono::milliseconds(120);
        CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 15000));
        bia->pace = std::chrono::milliseconds(5);
        copy->answerAsks = false, ana->answerAsks = false;   // nobody sends Bia's state: the copy, then Ana, miss the timeout
        bia->client.requestPromoteState();
        std::this_thread::sleep_for(std::chrono::milliseconds(4000));   // both timeouts and their leads: the transfer gave up
        copy->answerAsks = true;
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 20000));
        std::vector<uint8_t> got;
        uint32_t from = 0;
        CHECK(!bia->client.snapshot(got, from));   // Cy's state went to Cy only
        CHECK(!ana->failed && !copy->failed && !cy->failed);
    }

    // A member currently being repaired must not be demoted if its proposals fall behind the server clock during the repair.
    TEST(repairing_seat_is_not_demoted_when_falling_behind_clock)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.clockGraceMs = 0;
        cfg.clockBehindMs = 800;
        cfg.repairLoadMs = 15000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines, {}, true, {"", "demote=1 repair=1"});
        WorldMember *ana = members[0].get(), *bia = members[1].get();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return copy->frame > 60; }, 15000));

        // Trigger repair on Bia, then slow Bia well past clockBehindMs while still repairing: must NOT be demoted or kicked
        const uint32_t badFrom = (static_cast<uint32_t>(copy->frame) / WorldMember::kHashEvery + 3u) * WorldMember::kHashEvery;
        bia->wrongFrom = badFrom;
        CHECK(waitFor([&] { return bia->client.repairAt() != MatchClient::kNoFrame; }, 10000));
        std::vector<uint8_t> got;
        uint32_t snapFrame = 0;
        CHECK(waitFor([&] { return bia->client.snapshot(got, snapFrame); }, 15000));
        bia->pace = std::chrono::milliseconds(150);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(bia->client.demotedAt() == MatchClient::kNoFrame && bia->client.status() == MatchClient::Status::Running);
        // Resume and complete repair cleanly, then confirm demotion works normally again once repair ends
        bia->pace = std::chrono::milliseconds(5);
        bia->wrongFrom = MatchClient::kNoFrame;
        bia->client.restored(snapFrame);
        bia->client.repaired(snapFrame);
        CHECK(waitFor([&] { return copy->frame > snapFrame + 90u; }, 10000));
        CHECK(bia->client.status() == MatchClient::Status::Running && bia->client.demotedAt() == MatchClient::kNoFrame);
        bia->pace = std::chrono::milliseconds(150);
        CHECK(waitFor([&] { return bia->client.demotedAt() != MatchClient::kNoFrame; }, 10000));
        CHECK(!ana->failed && !copy->failed);
    }

    TEST(promote_watch_turbo_uses_server_seal_period)
    {
        // A Turbo world with step=2 still seals at proto::frameMs(2) = 33.333 ms (30 Hz), not Turbo's 16.667 ms vsync period
        const double sealMs = wotm_net::PromoteWatch::clockFrameMs(2);
        CHECK(std::abs(sealMs - wotm_net::proto::frameMs(2)) < 1e-9);
        CHECK(std::abs(wotm_net::PromoteWatch::clockFrameMs(1) - wotm_net::proto::frameMs(1)) < 1e-9);
        wotm_net::PromoteWatch w;
        bool promoted = false;
        for (uint32_t i = 0; i <= 60u && !promoted; ++i)
            promoted = w.update(500u + i, 501u + i, 0u, i * sealMs, sealMs);
        CHECK(promoted);
    }

    TEST(promote_watch_exact_95_percent_with_float_drift_and_deadlines)
    {
        // Accumulating 57 steps of 2000.0/57.0 drifts slightly above 2000.0 in IEEE-754; exact 95% must still pass
        wotm_net::PromoteWatch w;
        const double frameMs = wotm_net::PromoteWatch::clockFrameMs(2);
        const double step = 2000.0 / 57.0;
        double t = 0.0;
        for (uint32_t i = 0; i < 57u; ++i, t += step)
            CHECK(!w.update(500u + i, 501u + i, 0u, t, frameMs));
        CHECK(t >= 2000.0);
        CHECK(w.update(557u, 558u, 0u, t, frameMs));

        // Deadlines are unconditional on holding() (cover Turbo, slow steady pace, missing Takeover, and failed state transfer)
        CHECK(!wotm_net::PromoteWatch::waitTimedOut(wotm_net::PromoteWatch::kWaitStateMs));
        CHECK(wotm_net::PromoteWatch::waitTimedOut(wotm_net::PromoteWatch::kWaitStateMs + 1.0));
        CHECK(!wotm_net::PromoteWatch::holdTimedOut(wotm_net::PromoteWatch::kHoldTimeoutMs));
        CHECK(wotm_net::PromoteWatch::holdTimedOut(wotm_net::PromoteWatch::kHoldTimeoutMs + 1.0));
    }

    TEST(promote_retry_resends_when_stream_persists_and_clears_on_silence)
    {
        using PR = wotm_net::PromoteRetry;
        PR r;
        CHECK(!r.active());
        r.arm(1000.0);
        CHECK(r.active() && r.retries() == 0u);
        // Within grace window: stream frames already in flight do not trigger resend
        CHECK(r.poll(true, 1500.0) == PR::Action::None);
        CHECK(r.poll(true, 2400.0) == PR::Action::None);
        // Past grace window: resend up to kMaxRetries times
        CHECK(r.poll(true, 2500.0) == PR::Action::Resend && r.retries() == 1u);
        CHECK(r.poll(true, 3500.0) == PR::Action::None);
        CHECK(r.poll(true, 4000.0) == PR::Action::Resend && r.retries() == 2u);
        CHECK(r.poll(true, 5500.0) == PR::Action::Resend && r.retries() == 3u);
        // One more interval past max retries: reports Exhausted and disarms
        CHECK(r.poll(true, 7000.0) == PR::Action::Exhausted && !r.active());

        // Normal accepted Promote: no stream frames arrive; disarms cleanly after kQuietMs
        PR ok;
        ok.arm(0.0);
        CHECK(ok.poll(false, 4900.0) == PR::Action::None && ok.active());
        CHECK(ok.poll(false, 5000.0) == PR::Action::None && !ok.active());
    }

    // If every donor fails to send the state, the server keeps the stream-first joiner seated (refuseWaitingJoiners skips thin seats);
    // once the client's wait deadline calls setThin(true), retained inputs are discarded so memory stays bounded
    TEST(stream_first_donor_failure_keeps_seat_and_set_thin_discards_inputs)
    {
        CopyStarts starts;
        ServerConfig cfg = thinPlayerConfig(starts);
        cfg.snapshotTimeoutMs = 500;
        RunningServer rs(cfg);
        LineSocket a, t;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        ana->answerAsks = false;
        copy->answerAsks = false;
        CHECK(waitFor([&] { return ana->frame > 100; }, 15000));
        CHECK(joinWorld(t, cfg.port, "Tia", 2, "b1", "promote=1") == "JOINED WRLD");
        const auto match = p::keyValues(p::words(readUntil(t, "MATCH")));
        ClientConfig tc = joinerConfig(cfg, match);
        tc.thin = false;
        ThinPlayer tia;
        std::string err;
        CHECK(tia.client.start(tc, err) && waitStartedRunning(tia.client, 5000));
        const uint32_t start = thinStartOf(tia.client);   // its ThinStart
        tia.play(start);
        CHECK(waitFor([&] { return tia.client.takeoverFrame() != MatchClient::kNoFrame; }, 5000));
        // Wait well past 2 * snapshotTimeoutMs (both copy and ana fail to donate) and past 260 frames
        CHECK(waitFor([&] { return tia.client.firstMissing() > start + 260u; }, 15000));
        // Server kept Tia seated (Running) despite donor failure, and no snapshot arrived
        CHECK(tia.client.status() == MatchClient::Status::Running);
        std::vector<uint8_t> snap;
        uint32_t snapFrame = 0;
        CHECK(!tia.client.snapshot(snap, snapFrame));
        // Wait timeout fallback calls setThin(true), discarding accumulated inputs
        tia.client.setThin(true);
        const uint32_t before = tia.client.firstMissing();
        CHECK(waitFor([&] { return tia.client.firstMissing() > before + 5u; }, 5000));
        CHECK(tia.client.input(0, start) == PadState{});
        CHECK(!ana->failed && !copy->failed);
    }

    // a thin spectator in a browser (WebSocket) gets frames far bigger than what the server may queue for a WebSocket (256 KB) whole: the
    // parts go one by one as its connection takes them (Server::sendScenes, as the state's parts do). On loopback the system's socket
    // buffers take even a whole burst, so this shows the big frames arrive, not the slow link a burst would close
    TEST(thin_spectator_over_websocket_gets_frames_bigger_than_the_send_queue)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        cfg.wsPort = freePort();
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        BigSceneSender sender(*copy, 1500000, 100);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        const auto match = watchThin(cfg, w, "Wes");
        CHECK(match.count("thin"));
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        c.host = wsUrl(cfg, "/match");
        std::string err;
        CHECK(wes.start(c, err) && waitStartedRunning(wes, 5000));
        uint32_t first = 0, frame = 0;
        std::vector<uint8_t> got;
        CHECK(waitFor([&] { return wes.takeScene(first, got); }, 10000));
        CHECK(got == drawingOf(first, 1500000));   // the first frame goes alone: about 1.5 MB, 46 parts
        CHECK(waitFor([&] { return wes.takeScene(frame, got) && frame > first; }, 10000));
        CHECK(wes.status() == MatchClient::Status::Running && !ana->failed && !copy->failed);
    }

    // past ServerConfig::thinSpectators a spectator that asks to only draw watches as a plain one
    TEST(thin_spectators_are_capped)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        cfg.thinSpectators = 1;
        RunningServer rs(cfg);
        LineSocket a, w1, w2;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        CHECK(watchThin(cfg, w1, "Wes").count("thin"));
        CHECK(!watchThin(cfg, w2, "Xia").count("thin"));
        CHECK(!ana->failed && !copy->failed);
    }

    // without the server's copy there is no drawing: a thin spectator of a fight whose copy could not start watches as a plain one, and
    // one watching when the copy leaves is told so and taken out (it can watch again, as a plain one)
    TEST(thin_spectator_needs_the_copy)
    {
        {
            CopyStarts starts;
            starts.startable = false;
            ServerConfig cfg = thinConfig(starts);
            RunningServer rs(cfg);
            LineSocket a, w;
            std::map<std::string, std::string> fight;
            auto ana = startWorldFight(cfg, a, fight);
            CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
            CHECK(!watchThin(cfg, w, "Wes").count("thin"));
        }
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        auto copy = playCopy(starts.wait());
        auto sender = std::make_unique<SceneSender>(*copy);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        const auto match = watchThin(cfg, w, "Wes");
        MatchClient wes;
        ClientConfig c = joinerConfig(cfg, match);
        c.watch = true;
        std::string err;
        CHECK(match.count("thin") && wes.start(c, err) && waitStartedRunning(wes, 5000));
        uint32_t f = 0;
        std::vector<uint8_t> got;
        CHECK(waitFor([&] { return wes.takeScene(f, got); }, 5000));
        sender.reset();
        copy->halt();
        copy->client.stop();
        CHECK(waitFor([&] { return wes.status() == MatchClient::Status::Rejected; }, 10000));
        CHECK(wes.message().find("drawing") != std::string::npos);
        CHECK(!ana->failed && ana->client.status() == MatchClient::Status::Running);
    }

    // a thin spectator needs no state, so a fight that cannot send one (a member below drop-in's wire level) still takes it mid-fight
    TEST(thin_spectator_needs_no_drop_in)
    {
        CopyStarts starts;
        ServerConfig cfg = thinConfig(starts);
        RunningServer rs(cfg);
        LineSocket a, w;
        hello(a, cfg.port, "b1", "wire=" + std::to_string(p::kWireDropIn - 1));
        a.sendLine("JOIN WRLD Ana 3");
        CHECK(readUntil(a, "") == "JOINED WRLD");
        Member mm;
        mm.match = worldMatch(a);
        ClientConfig c = clientFor(cfg.port, mm);
        c.bots = p::seatList(mm.match.count("bots") ? mm.match.at("bots") : "", 8);
        WorldMember ana;
        std::string err;
        CHECK(ana.client.start(c, err) && waitStartedRunning(ana.client, 5000));
        ana.play();
        auto copy = playCopy(starts.wait());
        CHECK(waitFor([&] { return ana.frame > 30; }, 10000));
        CHECK(watchThin(cfg, w, "Wes").count("thin"));
        CHECK(!ana.failed && !copy->failed);
    }

    // ---- Idle world members and watchers ----

    // a world member or watcher out of a live fight that does nothing for worldIdleMs is taken out with an IDLE line (its page says why
    // and goes back to the choice); a chat line counts as something done, and a name taken out may join again at once
    TEST(world_idle_member_and_watcher_are_taken_out_out_of_a_fight)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 30000;   // no fight starts: nobody is in a live fight
        cfg.worldIdleMs = 1000;
        RunningServer rs(cfg);
        LineSocket a, w, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        CHECK(joinWorld(b, cfg.port, "Bia", 4) == "JOINED WRLD");
        for (int i = 0; i < 4; ++i)   // Bia chats every 300 ms, past the time Ana and Wes are taken out
        {
            b.sendLine("CHAT hello " + std::to_string(i));
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(readUntil(a, "IDLE") == "IDLE WRLD 1");   // the minutes it idled, rounded up
        CHECK(readUntil(w, "IDLE") == "IDLE WRLD 1");
        CHECK(readUntil(b, "IDLE", 300).empty());
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a2, "IDLE", 300).empty());
    }

    // a fighter in a running world fight is never taken out for idling, however long; once the fight is over (the rotation) the reloaded
    // page of one who sent only the neutral pad is taken out before the next fight, and one who pressed comes back to fight
    TEST(world_idle_fighter_stays_while_its_fight_runs_and_is_taken_out_after_it)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 2500;
        cfg.worldVoteMs = 0;
        cfg.worldIdleMs = 1000;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto members = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        members[0]->idle = true;   // Ana stops pressing at once; Bia presses until the fight ends
        const std::string anaEnd = linesUntil(*lines[0], "LEFT WRLD");
        CHECK(anaEnd.find("rotating") != std::string::npos && anaEnd.find("IDLE") == std::string::npos);
        CHECK(linesUntil(*lines[1], "LEFT WRLD").find("IDLE") == std::string::npos);
        for (auto &m : members)
            m->halt();
        LineSocket a2, b2;   // the reloaded pages join again
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(joinWorld(b2, cfg.port, "Bia", 4) == "JOINED WRLD");
        CHECK(readUntil(a2, "IDLE") == "IDLE WRLD 1");
        CHECK(readUntil(b2, "MATCH").rfind("MATCH", 0) == 0);
    }

    // a watcher receiving a fight is present: never taken out for idling while the fight runs (watching costs no copy hours), and
    // once the fight is over its reloaded page, idle in the lobby between fights, is taken out
    TEST(world_watcher_receiving_a_fight_stays_and_is_taken_out_between_fights)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldRotateMs = 4000;
        cfg.worldVoteMs = 0;
        cfg.worldIdleMs = 1000;
        RunningServer rs(cfg);
        LineSocket a, w;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        auto wes = playWatcher(cfg, w);   // it takes the room's state and runs the fight, as a watching page does
        CHECK(waitFor([&] { return wes->frame > 30; }));   // it receives the fight, well past worldIdleMs before the rotation
        const std::string wesEnd = linesUntil(w, "LEFT WRLD", 8000);
        CHECK(wesEnd.find("rotating") != std::string::npos && wesEnd.find("IDLE") == std::string::npos);
        ana->halt();
        wes->halt();
        LineSocket w2;   // the reloaded page watches again and waits in the lobby
        CHECK(watchWorld(w2, cfg.port, "Wes") == "JOINED WRLD");
        CHECK(readUntil(w2, "IDLE") == "IDLE WRLD 1");
    }

    // a fight still loading (its match made, not started yet) is a fight: neither its fighter nor its watcher is taken out for idling
    TEST(world_idle_fighter_and_watcher_of_a_loading_fight_stay)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldIdleMs = 600;
        RunningServer rs(cfg);
        LineSocket a, w;
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "MATCH").rfind("MATCH", 0) == 0);   // her game never comes: the fight stays loading
        CHECK(readUntil(w, "MATCH").rfind("MATCH", 0) == 0);
        CHECK(readUntil(a, "IDLE", 1500).empty());
        CHECK(readUntil(w, "IDLE", 300).empty());
    }

    // ---- Global world: bots off (docs/investigacoes/2026-12-07/world-bots-off) ----

    // bots-on world lines stay byte-identical: no starter=, bots=, locked=, or restart_in= on WORLD, SETTINGS, or LOBBY
    TEST(world_bots_off_leaves_bots_on_lines_byte_identical)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 200;
        RunningServer rs(cfg);
        LineSocket a, probe;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        const std::string w = readUntil(a, "WORLD ");
        CHECK(w.find("starter=") == std::string::npos && w.find("bots=") == std::string::npos &&
              w.find("locked=") == std::string::npos && w.find("restart_in=") == std::string::npos);
        readUntil(a, "MATCH");
        hello(probe, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        probe.sendLine("LIST");
        const std::string listed = readUntil(probe, "LOBBY WRLD");
        CHECK(listed.find("bots=") == std::string::npos);
    }

    // the first fighter to join the waiting world (the countdown starter) may turn bots off during the countdown; the fight then seats
    // only the humans with no bots or --world-monsters extras, and other settings stay fixed
    TEST(world_bots_off_starter_toggles_during_countdown_and_seats_only_humans)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 600;
        cfg.worldMonsters = 12;
        cfg.worldBuild = "b1";
        std::mutex envMu;
        std::map<std::string, std::string> copyEnv;
        cfg.simStart = [&](const std::vector<std::string> &env) {
            std::lock_guard<std::mutex> lk(envMu);
            copyEnv.clear();
            for (const std::string &e : env)
                if (const size_t eq = e.find('='); eq != std::string::npos)
                    copyEnv[e.substr(0, eq)] = e.substr(eq + 1);
            return true;
        };
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "WORLD ").find("bots=0") == std::string::npos);
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        CHECK(readUntil(b, "WORLD ").find("bots=0") == std::string::npos);

        // non-starter is refused; other settings and bad values are refused
        b.sendLine("SET bots=0");
        CHECK(readUntil(b, "ERROR").find("countdown") != std::string::npos);
        a.sendLine("SET stage=2");
        CHECK(readUntil(a, "ERROR").find("fixed") != std::string::npos);
        a.sendLine("SET bots=0 stage=2");
        CHECK(readUntil(a, "ERROR").find("fixed") != std::string::npos);
        a.sendLine("SET bots=2");
        CHECK(readUntil(a, "ERROR").find("bots=") != std::string::npos);

        // starter turns bots off, back on, then off again
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump bots=0");
        const std::string wOff = readUntil(a, "WORLD ");
        CHECK(wOff.find("bots=0") != std::string::npos && wOff.find("locked=1") == std::string::npos);
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        CHECK(readUntil(a, "WORLD ").find("bots=0") == std::string::npos);
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump bots=0");

        const auto ma = worldMatch(a);
        const auto mb = worldMatch(b);
        CHECK(ma.at("players") == "2" && mb.at("players") == "2");
        CHECK(ma.at("monsters") == "3,5" && ma.at("step") == "1" && !ma.count("bots"));
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> lk(envMu);
            return copyEnv.count("WOTM_PLAYERS") != 0u;
        }));
        {
            std::lock_guard<std::mutex> lk(envMu);
            CHECK(copyEnv["WOTM_PLAYERS"] == "2" && copyEnv["WOTM_MATCH"] == "3,5,9" && !copyEnv.count("WOTM_NETBOTS"));
        }

        // once the fight started, toggling bots is refused
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "ERROR").find("started") != std::string::npos);
    }

    // "Start now" (docs/investigacoes/2026-12-17/cold-join): the player who started the countdown can end it at once (SET start=1);
    // anyone else, a bad value, or a fight already on is refused
    TEST(world_start_now_ends_the_countdown_for_its_starter)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 60000;   // a long countdown: only Start now can end it within the test
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "WORLD ").find("start_in=") != std::string::npos);
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        b.sendLine("SET start=1");
        CHECK(readUntil(b, "ERROR").find("countdown") != std::string::npos);
        a.sendLine("SET start=2");
        CHECK(readUntil(a, "ERROR").find("start=") != std::string::npos);
        const auto t0 = std::chrono::steady_clock::now();
        a.sendLine("SET start=1");
        const auto ma = worldMatch(a);
        const auto mb = worldMatch(b);
        CHECK(ma.at("seed") == mb.at("seed") && ma.at("monsters") == mb.at("monsters"));   // one fight for both (bots fill the rest)
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
        a.sendLine("SET start=1");
        CHECK(readUntil(a, "ERROR").find("started") != std::string::npos);
    }

    TEST(world_bots_off_solo_runs_sixty_hz_with_server_clock_and_copy)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 250;
        cfg.serverClock = true;
        std::mutex envMu;
        std::map<std::string, std::string> copyEnv;
        cfg.simStart = [&](const std::vector<std::string> &env) {
            std::lock_guard<std::mutex> lk(envMu);
            for (const std::string &e : env)
                if (const size_t eq = e.find('='); eq != std::string::npos)
                    copyEnv[e.substr(0, eq)] = e.substr(eq + 1);
            return true;
        };
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        const auto m = worldMatch(a);
        CHECK(m.at("players") == "1" && m.at("monsters") == "3" && m.at("step") == "1" && m.at("clock") == "1" && !m.count("bots"));
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> lk(envMu);
            return copyEnv.count("WOTM_PLAYERS") != 0u;
        }));
        std::lock_guard<std::mutex> lk(envMu);
        CHECK(copyEnv["WOTM_PLAYERS"] == "1" && copyEnv["WOTM_MATCH"] == "3,9" && !copyEnv.count("WOTM_NETBOTS"));
    }

    TEST(world_bots_off_starter_handover_and_reset_when_fighters_leave)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 2500;
        RunningServer rs(cfg);
        LineSocket a, b, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        readUntil(b, "WORLD ");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        // Ana leaves: starter passes to Bia (first remaining fighter), keeping bots=0; Bia can toggle back
        a.sendLine("LEAVE");
        CHECK(readUntil(a, "LEFT") == "LEFT WRLD");
        const std::string handed = readUntil(b, "WORLD WRLD waiting seats=1/8");
        CHECK(handed.find("bots=0") != std::string::npos && handed.find("locked=1") == std::string::npos);
        b.sendLine("SET bots=1");
        CHECK(readUntil(b, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        b.sendLine("SET bots=0");
        CHECK(readUntil(b, "SETTINGS").find("bots=0") != std::string::npos);
        // Bia leaves (watcher Wes still stays): bots-off resets and the next fighter becomes starter with bots on
        b.sendLine("LEAVE");
        CHECK(readUntil(b, "LEFT") == "LEFT WRLD");
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 1) == "JOINED WRLD");
        const std::string fresh = readUntil(c, "WORLD ");
        CHECK(fresh.find("bots=0") == std::string::npos);
        c.sendLine("SET bots=0");
        CHECK(readUntil(c, "SETTINGS").find("bots=0") != std::string::npos);
    }

    // Important #1 + Minor #7 + Minor #9: restart locks bots off (joiner cannot flip bots back on), LOBBY marks bots=0,
    // and a duplicate name still in the running match (whose lobby connection closed) hits nameInMatch(false) without disturbing the fight
    TEST(world_bots_off_mid_fight_join_restarts_and_locks_bots_off)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 200;
        cfg.worldRestartGraceMs = 400;
        cfg.worldRotateMs = 60000;
        cfg.worldRestartCooldownMs = 30000;
        RunningServer rs(cfg);
        LineSocket a, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        const auto m1 = worldMatch(a);
        CHECK(m1.at("players") == "1" && m1.at("stage") == "9" && m1.at("step") == "1" && !m1.count("bots"));
        CHECK(worldMatch(w).at("watch") == "1");

        // LIST marks the running bots-off fight with bots=0 so the front panel can warn joiners
        LineSocket lister;
        hello(lister, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        lister.sendLine("LIST");
        const std::string listed = readUntil(lister, "LOBBY WRLD");
        CHECK(listed.find("playing 1/8") != std::string::npos && listed.find("bots=0") != std::string::npos);

        // connect Ana to the running fight, then close Ana's lobby socket so Ana is only in m->slots (exercises nameInMatch(false))
        Member ana;
        ana.match = m1;
        MatchClient mc;
        std::string err;
        CHECK(mc.start(clientFor(cfg.port, ana), err) && waitStartedRunning(mc, 5000));
        a.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        LineSocket dup, bad;
        CHECK(joinWorld(dup, cfg.port, "Ana", 5).find("ERROR name already taken") == 0u);
        CHECK(joinWorld(bad, cfg.port, "Bad", 5, "other").find("ERROR build differs") == 0u);
        CHECK(mc.status() != MatchClient::Status::Rejected);

        // Bia joins: restarts in the same city with bots locked off (joiner cannot flip bots back on)
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        CHECK(readUntil(b, "SETTINGS").find("bots=0") != std::string::npos);
        const std::string wb = readUntil(b, "WORLD ");
        CHECK(wb.find("waiting") != std::string::npos && wb.find("stage=9") != std::string::npos &&
              wb.find("bots=0") != std::string::npos && wb.find("locked=1") != std::string::npos && wb.find("starter=") == std::string::npos);
        b.sendLine("SET bots=1");
        CHECK(readUntil(b, "ERROR").find("countdown") != std::string::npos);

        const std::string wesOut = linesUntil(w, "LEFT WRLD");
        CHECK(wesOut.find("WORLD WRLD rotating stage=9 next=9 joiner=Bia") != std::string::npos);
        CHECK(waitFor([&] { return mc.status() == MatchClient::Status::Rejected; }));
        CHECK(mc.message().find("world-rotating next=9 joiner=Bia") != std::string::npos);
        mc.stop();

        // Ana rejoins during the countdown and both start a 2-human bots-off fight on the same stage
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto m2b = worldMatch(b);
        const auto m2a = worldMatch(a2);
        CHECK(m2b.at("players") == "2" && m2a.at("players") == "2" && m2b.at("stage") == "9" && m2b.at("step") == "1" && !m2b.count("bots"));
    }

    // Important #2: a joiner leaving during a restart does not flip bots back on; only once the grace window expires with nobody left
    // does bots return to on
    TEST(world_bots_off_joiner_leaving_during_restart_keeps_bots_off_until_grace_expires)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 200;
        cfg.worldRestartGraceMs = 450;
        cfg.worldRotateMs = 60000;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        readUntil(a, "MATCH");

        // Gus triggers restart, then leaves before Ana finishes reloading
        LineSocket g;
        CHECK(joinWorld(g, cfg.port, "Gus", 5) == "JOINED WRLD");
        readUntil(g, "WORLD ");
        g.sendLine("LEAVE");
        CHECK(readUntil(g, "LEFT") == "LEFT WRLD");

        // Ana returns inside the grace window: bots are STILL off and locked
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a2, "SETTINGS").find("bots=0") != std::string::npos);
        const std::string wa = readUntil(a2, "WORLD ");
        CHECK(wa.find("bots=0") != std::string::npos && wa.find("locked=1") != std::string::npos);
        const auto m2 = worldMatch(a2);
        CHECK(m2.at("players") == "1" && !m2.count("bots"));

        // another restart where the joiner leaves AND nobody returns until after grace expires: bots return to on
        LineSocket g2;
        cfg.worldRestartCooldownMs = 0;   // fresh server below tests grace expiry cleanly without waiting 30 s
        ServerConfig cfg2 = rotatingWorldConfig();
        cfg2.worldStartWaitMs = 150;
        cfg2.worldRestartGraceMs = 250;
        cfg2.worldRotateMs = 60000;
        RunningServer rs2(cfg2);
        LineSocket p1, p2, p3;
        CHECK(joinWorld(p1, cfg2.port, "Ana", 3) == "JOINED WRLD");
        readUntil(p1, "WORLD ");
        p1.sendLine("SET bots=0");
        CHECK(readUntil(p1, "SETTINGS").find("bots=0") != std::string::npos);
        readUntil(p1, "MATCH");
        CHECK(joinWorld(p2, cfg2.port, "Gus", 5) == "JOINED WRLD");
        readUntil(p2, "WORLD ");
        p2.sendLine("LEAVE");
        CHECK(readUntil(p2, "LEFT") == "LEFT WRLD");
        std::this_thread::sleep_for(std::chrono::milliseconds(400));   // grace expires with nobody left
        CHECK(joinWorld(p3, cfg2.port, "Cy", 1) == "JOINED WRLD");
        CHECK(readUntil(p3, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        const std::string wc = readUntil(p3, "WORLD ");
        CHECK(wc.find("bots=0") == std::string::npos && wc.find("locked=1") == std::string::npos);
    }

    // Important #3: a slow reloader returning after worldStartWaitMs but inside worldRestartGraceMs is waited for, so no second restart fires
    TEST(world_bots_off_slow_reload_waits_for_returning_fighter_without_second_restart)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 150;
        cfg.worldRestartGraceMs = 900;
        cfg.worldRotateMs = 60000;
        cfg.worldRestartCooldownMs = 30000;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        readUntil(a, "MATCH");

        LineSocket g;
        CHECK(joinWorld(g, cfg.port, "Gus", 5) == "JOINED WRLD");
        readUntil(g, "WORLD ");
        // sleep past worldStartWaitMs (150 ms) while still inside worldRestartGraceMs (900 ms): Gus must NOT have started solo
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        // as soon as Ana returns, both start together (players=2) with zero second restart
        const auto mg = worldMatch(g);
        const auto ma = worldMatch(a2);
        CHECK(mg.at("players") == "2" && ma.at("players") == "2" && !mg.count("bots"));
    }

    // Important #3/4: restarts are rate-limited whatever the fighter count (solo included); joiners arriving during cooldown wait in the
    // lobby and are all seated together when the next restart fires
    TEST(world_bots_off_restart_cooldown_queues_joiners_whatever_fighter_count)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 200;
        cfg.worldRotateMs = 60000;
        cfg.worldRestartCooldownMs = 700;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        readUntil(a, "MATCH");

        // restart #1: Bia joins (triggers cooldown of 700 ms); Ana returns, then Bia leaves so Ana is solo again
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto mb1 = worldMatch(b);
        const auto ma1 = worldMatch(a2);
        Member anaM, biaM;
        anaM.match = ma1, biaM.match = mb1;
        MatchClient mcA, mcB;
        std::string err;
        CHECK(mcA.start(clientFor(cfg.port, anaM), err) && mcB.start(clientFor(cfg.port, biaM), err));
        CHECK(waitStartedRunning(mcA, 5000) && waitStartedRunning(mcB, 5000));
        mcB.stop();
        b.close();
        // wait until Bia is dropped so Ana is solo (fighters == 1) while still inside the 700 ms cooldown
        CHECK(readUntil(a2, "WORLD WRLD fighting seats=1/8").size() > 0u);

        // Cy and Dan arrive during cooldown: neither is refused and Ana is NOT restarted yet
        LineSocket c, d;
        CHECK(joinWorld(c, cfg.port, "Cy", 1) == "JOINED WRLD");
        const std::string wc = readUntil(c, "WORLD ");
        CHECK(wc.find("fighting") != std::string::npos && wc.find("bots=0") != std::string::npos && wc.find("restart_in=") != std::string::npos);
        CHECK(joinWorld(d, cfg.port, "Dan", 4) == "JOINED WRLD");
        CHECK(readUntil(d, "WORLD ").find("restart_in=") != std::string::npos);
        CHECK(mcA.status() != MatchClient::Status::Rejected);

        // once cooldown expires, server restarts ONCE, keeping Cy and Dan in the waiting lobby while Ana reloads
        CHECK(linesUntil(a2, "LEFT WRLD").find("WORLD WRLD rotating stage=9 next=9 joiner=Cy") != std::string::npos);
        CHECK(waitFor([&] { return mcA.status() == MatchClient::Status::Rejected; }));
        mcA.stop();
        const std::string wcWait = readUntil(c, "WORLD WRLD waiting seats=2/8");
        CHECK(wcWait.find("bots=0") != std::string::npos && wcWait.find("locked=1") != std::string::npos);

        // Ana rejoins and all 3 are seated together
        LineSocket a3;
        CHECK(joinWorld(a3, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto m3c = worldMatch(c);
        const auto m3d = worldMatch(d);
        const auto m3a = worldMatch(a3);
        CHECK(m3c.at("players") == "3" && m3d.at("players") == "3" && m3a.at("players") == "3" && !m3c.count("bots"));
    }

    // a joiner queued in the restart cooldown whose countdown starts because everyone in the fight left (finishMatchIfEveryoneGone) gets
    // the restart's lock: bots stay off, its WORLD lines say locked=1, and the server refuses it a bots toggle
    TEST(world_bots_off_queued_joiner_promoted_by_an_empty_fight_is_locked)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 2000;
        // a grace far past the test's run (Ana comes back within it, so it holds nothing up) and a cooldown nothing in it reaches: Cy
        // stays queued until the fight empties, and a restart for Cy (restartWorldForJoin) would show the grace's countdown, not 2 s
        cfg.worldRestartGraceMs = 30000;
        cfg.worldRotateMs = 120000;
        cfg.worldRestartCooldownMs = 60000;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        a.sendLine("SET start=1");
        readUntil(a, "MATCH");
        LineSocket b;   // restart #1: Bia joins, Ana returns; the restarted fight has both
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto mb1 = worldMatch(b);
        const auto ma1 = worldMatch(a2);
        Member anaM, biaM;
        anaM.match = ma1, biaM.match = mb1;
        MatchClient mcA, mcB;
        std::string err;
        CHECK(mcA.start(clientFor(cfg.port, anaM), err) && mcB.start(clientFor(cfg.port, biaM), err));
        CHECK(waitStartedRunning(mcA, 5000) && waitStartedRunning(mcB, 5000));
        LineSocket c;   // Cy arrives in the cooldown: queued
        CHECK(joinWorld(c, cfg.port, "Cy", 1) == "JOINED WRLD");
        CHECK(readUntil(c, "WORLD ").find("restart_in=") != std::string::npos);
        mcA.stop(), mcB.stop();   // everyone in the fight leaves before the cooldown ends
        a2.close(), b.close();
        const auto w = p::keyValues(p::words(readUntil(c, "WORLD WRLD waiting", 5000)));
        // the empty fight's countdown (worldStartWaitMs), not a restart's held for its returning fighters (the grace)
        CHECK(w.count("start_in") && std::atoi(w.at("start_in").c_str()) <= 2);
        CHECK(w.count("bots") && w.at("bots") == "0" && w.count("locked") && w.at("locked") == "1");
        c.sendLine("SET bots=1");
        CHECK(readUntil(c, "ERROR").find("only the player who started the countdown") != std::string::npos);
    }

    // Minor #6: a bots-off restart preserves the city's rotation timer and returning fighters' votes
    TEST(world_bots_off_restart_preserves_rotation_timer_and_votes)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 250;
        cfg.worldRotateMs = 1500;
        cfg.worldVoteMs = 1200;
        cfg.worldRestartCooldownMs = 50;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        readUntil(a, "MATCH");
        // wait until vote opens, then Ana votes for city 1 (overriding default rotation next city 4)
        CHECK(linesUntil(a, "WORLD WRLD fighting seats=1/8 stage=9 ends_in=1 vote=1").size() > 0u);
        a.sendLine("VOTE 1");
        CHECK(readUntil(a, "WORLD ").find("next=1") != std::string::npos);

        // Bia joins and triggers restart on stage 9; Ana rejoins before rotation expires
        LineSocket b;
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a2).at("stage") == "9");
        CHECK(worldMatch(b).at("stage") == "9");

        // rotation fires on the preserved deadline with Ana's preserved vote winning (next=1, not 4)
        const std::string rot = linesUntil(a2, "WORLD WRLD rotating stage=9 next=1", 2000);
        CHECK(rot.find("next=1") != std::string::npos);
    }

    // a rotation keeps the bots-off choice for the fighters who come back to the next city: the next fight seats only the humans
    TEST(world_bots_off_survives_a_rotation_for_the_returning_fighters)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 1500;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        CHECK(joinWorld(b, cfg.port, "Bia", 5) == "JOINED WRLD");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        CHECK(worldMatch(a).at("players") == "2");
        CHECK(linesUntil(a, "LEFT WRLD").find("WORLD WRLD rotating stage=9 next=4") != std::string::npos);
        linesUntil(b, "LEFT WRLD");
        // both pages come back on their own, Bia first: the world still has bots off on the next city
        LineSocket b2, a2;
        CHECK(joinWorld(b2, cfg.port, "Bia", 5) == "JOINED WRLD");
        CHECK(readUntil(b2, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump bots=0");
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto m = worldMatch(a2);
        CHECK(m.at("stage") == "4" && m.at("players") == "2" && m.at("monsters") == "5,3" && !m.count("bots"));
    }

    // with nobody of the bots-off fight back by the end of the grace, the next city goes back to bots on
    TEST(world_bots_off_after_a_rotation_ends_when_no_fighter_comes_back)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 300;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=0");
        CHECK(readUntil(a, "SETTINGS").find("bots=0") != std::string::npos);
        readUntil(a, "MATCH");
        linesUntil(a, "LEFT WRLD");
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 7) == "JOINED WRLD");
        CHECK(readUntil(c, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump");
    }

    // ---- Global world: parked seats (--world-park-seats, docs/investigacoes/2026-12-07/world-bots-off/README.md section 4) ----

    ServerConfig parkedWorldConfig()
    {
        ServerConfig c = worldConfig();
        c.worldBots = false;   // bots off: the fight parks its free seats
        c.worldParkSeats = true;
        c.serverClock = true;
        return c;
    }

    // a bots-off fight with parked seats is a drop-in fight: every seat, the free ones parked (park=1, the server's bot inputs on them),
    // and a joiner takes one mid-fight with no restart while the others play on
    TEST(world_parked_bots_off_fight_takes_a_joiner_without_restart)
    {
        ServerConfig cfg = parkedWorldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("park") && fight.at("park") == "1" && fight.at("players") == std::to_string(cfg.maxPlayers) && fight.count("bots"));
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 30; }));
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed && !bia->failed);
    }

    // in a parked fight a member of seats 1 to 4 who leaves gives the seat back to the bot mark, so it parks as seats 5 to N do (without
    // parking such a seat stays the player's, neutral: a monster standing still on the stage)
    TEST(world_parked_seat_of_a_starter_who_leaves_parks)
    {
        ServerConfig cfg = parkedWorldConfig();
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        WorldMember *ana = ms[0].get(), *bia = ms[1].get();
        CHECK(waitFor([&] { return ana->frame > 60 && bia->frame > 60; }, 10000));
        const size_t seat = static_cast<size_t>(bia->client.localPlayer());
        CHECK(seat < 4u);
        bia->halt();
        bia->client.stop();
        const uint32_t at = ana->frame;
        CHECK(waitFor([&] { return ana->frame > at + 90; }, 10000));
        const auto in = ana->inputsOf(ana->frame - 10u);
        CHECK(in.size() > seat && in.at(seat).bot());
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed);
    }

    // parked seats need every member to know them (wire level kWirePark): with one below it the bots-off fight seats only the humans and
    // a joiner restarts it, as without the flag
    TEST(world_parked_needs_every_member_to_know_parked_seats)
    {
        ServerConfig cfg = parkedWorldConfig();
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        LineSocket a, b;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        hello(b, cfg.port, "b1", "wire=" + std::to_string(p::kWirePark - 1));
        b.sendLine("JOIN WRLD Bia 2");
        CHECK(readUntil(b, "") == "JOINED WRLD");
        const auto m = worldMatch(a);
        CHECK(!m.count("park") && m.at("players") == "2" && !m.count("bots"));
    }

    // without --world-park-seats a bots-off fight is as before: the humans only, no park
    TEST(world_parked_seats_off_by_default)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto m = worldMatch(a);
        CHECK(!m.count("park") && m.at("players") == "1" && !m.count("bots"));
    }

    // the game's players in a parked fight are its starters, at least the seats past the twelve AIs the game holds (TheGame::m_monsters
    // has the players in [0..3] and the AIs in [4..15]): 8 of 8 humans on 8 seats after a solo start, 13 of 16 on 16
    TEST(world_parked_game_players_are_the_starters_and_the_seats_past_twelve)
    {
        CHECK(p::parkedGamePlayers(1, 8) == 1 && p::parkedGamePlayers(2, 8) == 2 && p::parkedGamePlayers(4, 8) == 4);
        CHECK(p::parkedGamePlayers(6, 8) == 4);   // starters past 4 hold pad seats
        CHECK(p::parkedGamePlayers(1, 16) == 4 && p::parkedGamePlayers(3, 16) == 4 && p::parkedGamePlayers(9, 16) == 4);
        CHECK(p::parkedGamePlayers(1, 13) == 1 && p::parkedGamePlayers(1, 14) == 2);
        CHECK(p::parkedGamePlayers(0, 8) == 1);
    }

    // a solo start of a parked fight is the game's one player (park=1) and seven pad seats, so a joiner takes seat 2
    TEST(world_parked_solo_start_lets_a_joiner_take_seat_2)
    {
        ServerConfig cfg = parkedWorldConfig();
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("park") && fight.at("park") == "1");
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(bia->client.localPlayer() == 1);
        CHECK(ana->client.status() == MatchClient::Status::Running && !ana->failed && !bia->failed);
    }

    // two starters are the game's two players (park=2): a joiner takes seat 3
    TEST(world_parked_two_starters_are_the_games_two_players)
    {
        ServerConfig cfg = parkedWorldConfig();
        cfg.worldStartWaitMs = 600;
        RunningServer rs(cfg);
        std::vector<std::unique_ptr<LineSocket>> lines;
        auto ms = startWorldMembers(cfg, {"Ana", "Bia"}, lines);
        CHECK(waitFor([&] { return ms[0]->frame > 30 && ms[1]->frame > 30; }, 10000));
        LineSocket c;
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(cy->client.localPlayer() == 2);
    }

    // on 16 seats the game needs 4 players for its 12 AIs, so a solo start parks seats 2 to 4 for good and a joiner takes a seat from 5 up
    TEST(world_parked_solo_start_on_sixteen_seats_keeps_four_game_players)
    {
        ServerConfig cfg = parkedWorldConfig();
        cfg.maxPlayers = 16, cfg.worldBuild = "b1";
        RunningServer rs(cfg);
        LineSocket a, b;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("park") && fight.at("park") == "4" && fight.at("players") == "16");
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(bia->client.localPlayer() >= 4);
    }

    // a joiner who leaves a pad seat of a solo start gives it back: it parks and the next joiner takes it again
    TEST(world_parked_pad_seat_left_by_a_joiner_is_taken_again)
    {
        ServerConfig cfg = parkedWorldConfig();
        RunningServer rs(cfg);
        LineSocket a, b, c;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(waitFor([&] { return ana->frame > 30; }, 10000));
        auto bia = startJoiner(cfg, b, "Bia");
        CHECK(waitFor([&] { return bia->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(bia->client.localPlayer() == 1);
        bia->halt();
        bia->client.stop();
        CHECK(waitFor([&] { const auto in = ana->inputsOf(ana->frame - 5u); return in.size() > 1u && in[1].bot(); }, 10000));
        auto cy = startJoiner(cfg, c, "Cy");
        CHECK(waitFor([&] { return cy->client.takeoverFrame() != MatchClient::kNoFrame; }, 15000));
        CHECK(cy->client.localPlayer() == 1);
    }

#ifndef _WIN32   // (the copy host's stand-in runs /bin/sh)
    // a parked bots-off fight is a drop-in fight, so a copy host that connects mid-fight starts its copy (#485), with WOTM_NETPARK
    TEST(world_parked_bots_off_fight_gets_a_late_copy)
    {
        const fs::path dir = tempDir("parkedcopy");
        ServerConfig cfg = hostedCopyConfig(dir);
        cfg.worldBots = false;
        cfg.worldParkSeats = true;
        cfg.serverClock = true;
        RunningServer rs(cfg);
        LineSocket a;
        std::map<std::string, std::string> fight;
        auto ana = startWorldFight(cfg, a, fight);
        CHECK(fight.count("park") && fight.at("park") == "1");
        CHECK(waitFor([&] { return ana->frame > 60; }, 10000));
        RunningCopyHost host(copyHostConfig(cfg, dir, kHostedCopyScript));
        const auto env = hostedCopyEnv(dir);
        CHECK(env.count("WOTM_NETJOIN") && env.at("WOTM_NETJOIN") == "1" && env.count("WOTM_NETPARK") && env.at("WOTM_NETPARK") == "1");
        if (env.empty())
            return;
        auto copy = playCopy(env);
        CHECK(waitForDiag(dir / "diag", "event=sim_referee").find("event=sim_referee") != std::string::npos);
        CHECK(!ana->failed && !copy->failed);
    }
#endif

    // ---- Global world: no bots unless the countdown starter turns them on (the server's default; --world-bots seats them) ----

    // a world on the server's defaults: the starter's countdown has bots off, and with nobody turning them on the fight seats only
    // the humans
    TEST(world_has_no_bots_by_default)
    {
        CHECK(!ServerConfig{}.worldBots);
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 250;
        RunningServer rs(cfg);
        LineSocket a, probe;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump bots=0");
        const std::string w = readUntil(a, "WORLD ");
        CHECK(w.find("bots=0") != std::string::npos && w.find("locked=1") == std::string::npos);
        const auto m = worldMatch(a);
        CHECK(m.at("players") == "1" && m.at("monsters") == "3" && !m.count("bots"));
        hello(probe, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        probe.sendLine("LIST");
        CHECK(readUntil(probe, "LOBBY WRLD").find("bots=0") != std::string::npos);
    }

    // the starter enables bots during the countdown: the fight fills the empty seats with bots
    TEST(world_starter_enables_bots_and_the_fight_fills_its_seats)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 400;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        CHECK(readUntil(a, "WORLD ").find("bots=0") == std::string::npos);
        const auto m = worldMatch(a);
        CHECK(m.at("players") == "8" && matchField(m, "bots") == "1,2,3,4,5,6,7");
    }

    // the lobby list counts only the people in a world fight, never its bots: a bots-on fight of one is "1/8" (the front panel
    // offers Join), not a full "8/8"
    TEST(world_list_counts_the_fighters_not_the_bots)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldStartWaitMs = 200;
        RunningServer rs(cfg);
        LineSocket a, probe;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a).at("players") == "8");
        hello(probe, cfg.port, "b1", "wire=" + std::to_string(p::kWire));
        probe.sendLine("LIST");
        CHECK(readUntil(probe, "LOBBY WRLD") == "LOBBY WRLD playing 1/8 open World - Ana watching=0");
    }

    // once the world has no fighter left, the next starter's countdown is back to no bots
    TEST(world_goes_back_to_no_bots_when_its_fighters_leave)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        a.sendLine("LEAVE");
        CHECK(readUntil(a, "LEFT") == "LEFT WRLD");
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 1) == "JOINED WRLD");
        CHECK(readUntil(c, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump bots=0");
        CHECK(readUntil(c, "WORLD ").find("bots=0") != std::string::npos);
    }

    // a world with nobody seated is quiet: a lone watcher hears its WORLD line about once a second, not on every server tick
    TEST(world_lone_watcher_hears_the_world_about_once_a_second)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        RunningServer rs(cfg);
        LineSocket w;
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        int worldLines = 0;
        std::string line;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (std::chrono::steady_clock::now() < until)
            if (w.readLine(line, 100) && line.rfind("WORLD ", 0) == 0u)
                ++worldLines;
        CHECK(worldLines <= 4);
    }

    // the last fighter leaves after enabling bots: the watchers' next WORLD line already says bots are off, and so does the next
    // fighter's countdown
    TEST(world_last_fighter_leaving_turns_bots_back_off_at_once)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 600000;
        RunningServer rs(cfg);
        LineSocket a, w;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        a.sendLine("LEAVE");
        CHECK(readUntil(a, "LEFT") == "LEFT WRLD");
        CHECK(readUntil(w, "WORLD WRLD waiting seats=0/8").find("bots=0") != std::string::npos);
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 1) == "JOINED WRLD");
        CHECK(readUntil(c, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump bots=0");
    }

    // the grace after a rotation ends with only a watcher back: the next fighter's countdown has no bots
    TEST(world_rotation_grace_ending_with_only_watchers_goes_back_to_no_bots)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 600;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a).at("players") == "1");
        linesUntil(a, "LEFT WRLD");
        LineSocket w;
        CHECK(watchWorld(w, cfg.port, "Wes") == "JOINED WRLD");
        std::this_thread::sleep_for(std::chrono::milliseconds(900));
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 1) == "JOINED WRLD");
        CHECK(readUntil(c, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump bots=0");
    }

    // bots the starter enabled stay on across a rotation for the fighters who come back to the next city
    TEST(world_enabled_bots_stay_on_across_a_rotation_for_the_returning_fighters)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 1500;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        CHECK(worldMatch(a).at("players") == "8");
        CHECK(linesUntil(a, "LEFT WRLD").find("WORLD WRLD rotating stage=9 next=4") != std::string::npos);
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(readUntil(a2, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump");
        const auto m = worldMatch(a2);
        CHECK(m.at("stage") == "4" && m.at("players") == "8" && matchField(m, "bots") == "1,2,3,4,5,6,7");
    }

    // with nobody of the bots-on fight back by the end of the grace, the next city goes back to no bots
    TEST(world_enabled_bots_go_back_off_when_nobody_comes_back_after_a_rotation)
    {
        ServerConfig cfg = rotatingWorldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 120;
        cfg.worldRestartGraceMs = 300;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        readUntil(a, "WORLD ");
        a.sendLine("SET bots=1");
        CHECK(readUntil(a, "SETTINGS") == "SETTINGS WRLD stage=9 wins=0 mods=jump");
        CHECK(worldMatch(a).at("players") == "8");
        linesUntil(a, "LEFT WRLD");
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        LineSocket c;
        CHECK(joinWorld(c, cfg.port, "Cy", 7) == "JOINED WRLD");
        CHECK(readUntil(c, "SETTINGS") == "SETTINGS WRLD stage=4 wins=0 mods=jump bots=0");
    }

    // a page that reloads before its game reached the no-bots fight comes back under its own name: its seat was never played, so
    // the JOIN restarts the fight with it (a seat whose game plays on keeps its name: world_bots_off_mid_fight_join_restarts_*)
    TEST(world_reloaded_page_rejoins_its_no_bots_fight_under_its_name)
    {
        ServerConfig cfg = worldConfig();
        cfg.worldBots = false;
        cfg.worldStartWaitMs = 200;
        cfg.worldRestartGraceMs = 400;
        RunningServer rs(cfg);
        LineSocket a;
        CHECK(joinWorld(a, cfg.port, "Ana", 3) == "JOINED WRLD");
        CHECK(worldMatch(a).at("players") == "1");
        a.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        LineSocket a2;
        CHECK(joinWorld(a2, cfg.port, "Ana", 3) == "JOINED WRLD");
        const auto m = worldMatch(a2, worldMatchDue(cfg) + std::chrono::milliseconds(cfg.worldRestartGraceMs));
        CHECK(m.at("players") == "1" && m.at("monsters") == "3" && !m.count("bots"));
    }

    // ---- The child process the server starts for its own copy of a world fight (wotm_child_process.hpp) ----

#ifndef _WIN32
    // it runs the program with exactly the environment, folder and log given, and how it ended is read without waiting for it
    TEST(child_process_runs_with_its_environment_folder_and_log_and_is_reaped)
    {
        const fs::path dir = tempDir("child");
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = "/bin/sh";
        s.args = {"-c", "echo \"$GREETING:$HOME\" > out.txt; pwd >> out.txt; echo to-the-log; exit 7"};
        s.env = {"GREETING=hi"};
        s.dir = dir.string();
        s.log = (dir / "child.log").string();
        std::string err;
        CHECK(c.start(s, err) && c.pid() > 0);
        CHECK(waitFor([&] { return !c.running(); }));
        CHECK(c.exitStatus() == 7);
        CHECK(readFile(dir / "out.txt") == "hi:\n" + fs::canonical(dir).string() + "\n");   // HOME is not passed on
        CHECK(readFile(dir / "child.log") == "to-the-log\n");
    }

    // stop() ends one that runs on: SIGTERM first, SIGKILL when it does not end within the grace; a program that is not there is
    // refused at start
    TEST(child_process_stop_ends_one_that_runs_on_and_a_missing_program_is_refused)
    {
        const fs::path dir = tempDir("childstop");
        wotm_net::ChildProcess::Spec s;
        s.program = "/bin/sh";
        s.dir = dir.string();
        std::string err;
        wotm_net::ChildProcess polite, stubborn, none;
        s.args = {"-c", "exec sleep 30"};
        CHECK(polite.start(s, err));
        s.args = {"-c", "trap '' TERM; while :; do sleep 0.05; done"};
        CHECK(stubborn.start(s, err));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(polite.running() && stubborn.running());
        polite.stop(2000);
        CHECK(!polite.running() && polite.exitStatus() == 128 + SIGTERM);
        const auto t0 = std::chrono::steady_clock::now();
        stubborn.stop(300);
        CHECK(!stubborn.running() && stubborn.exitStatus() == 128 + SIGKILL);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
        s.program = (dir / "no-such-program").string();
        CHECK(!none.start(s, err) && err.find("no-such-program") != std::string::npos && !none.running());
    }

    // the child holds none of the server's descriptors (its listening sockets, its players' connections): the end of a pipe the server
    // opened is closed for good once the server closes it, while the child still runs
    TEST(child_process_holds_none_of_the_servers_descriptors)
    {
        const fs::path dir = tempDir("childfds");
        int ends[2];
        CHECK(::pipe(ends) == 0);
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = "/bin/sh";
        s.args = {"-c", "exec sleep 30"};
        s.dir = dir.string();
        std::string err;
        CHECK(c.start(s, err));
        ::close(ends[1]);
        pollfd p{ends[0], POLLIN, 0};
        char byte = 0;
        CHECK(::poll(&p, 1, 2000) == 1 && ::read(ends[0], &byte, 1) == 0);
        ::close(ends[0]);
        c.stop(0);
    }

    // a program named relative to the server's folder runs, though the child runs in another folder
    TEST(child_process_runs_a_program_named_relative_to_the_servers_folder)
    {
        const fs::path dir = tempDir("childrel");
        const fs::path program = fs::path("child_process_test_program.sh");   // in the test's own folder
        std::ofstream(program) << "#!/bin/sh\necho ran > ran.txt\n";
        fs::permissions(program, fs::perms::owner_all);
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = program.string();
        s.dir = dir.string();
        std::string err;
        CHECK(c.start(s, err));
        CHECK(waitFor([&] { return !c.running(); }));
        CHECK(c.exitStatus() == 0 && readFile(dir / "ran.txt") == "ran\n");
        fs::remove(program);
    }

    // captureOutput reads stdout and stderr non-blockingly into output() and drains past the 4 KB cap without deadlocking
    TEST(child_process_captures_output_non_blocking_and_caps_large_writes)
    {
        const fs::path dir = tempDir("childcap");
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = "/bin/sh";
        s.args = {"-c", "echo first-line; echo err-line >&2; exit 3"};
        s.dir = dir.string();
        s.captureOutput = true;
        std::string err;
        CHECK(c.start(s, err));
        CHECK(waitFor([&] { return !c.running(); }));
        CHECK(c.exitStatus() == 3);
        CHECK(c.output().find("first-line") != std::string::npos && c.output().find("err-line") != std::string::npos);

        // writing > 64 KB must still finish cleanly without filling the pipe buffer
        s.args = {"-c", "i=0; while [ $i -lt 4000 ]; do printf '0123456789abcdef0123456789abcdef'; i=$((i + 1)); done"};
        CHECK(c.start(s, err));
        CHECK(waitFor([&] { return !c.running(); }, 5000));
        CHECK(c.exitStatus() == 0 && c.output().size() == 4096u);
    }

    // ---- the run's time limit per test (main: WOTM_NET_TEST_LIMIT_S) ----

    // a test that never ends, run only by the next test (WOTM_NET_TEST_HANG=1 in a child of this program); otherwise it passes at once
    TEST(test_limit_hang_target)
    {
        const char *hang = std::getenv("WOTM_NET_TEST_HANG");
        if (!hang || std::string(hang) != "1")
            return;
        for (;;)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // a test still running past the limit fails with its name and the run ends, so a wait the machine's load stretched without end
    // (waitFor counts its sleeps; RunDeadline adds the time the process was stalled) does not hold the run for good
    TEST(test_limit_fails_a_test_that_never_ends_and_ends_the_run)
    {
        const fs::path dir = tempDir("testlimit");
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = g_selfPath;
        s.args = {"test_limit_hang_target"};
        s.env = {"WOTM_NET_TEST_LIMIT_S=1", "WOTM_NET_TEST_HANG=1"};
        s.dir = dir.string();
        s.log = (dir / "child.log").string();
        std::string err;
        CHECK(c.start(s, err));
        const bool ended = waitFor([&] { return !c.running(); }, 10000);
        if (!ended)
            c.stop(500);
        CHECK(ended && c.exitStatus() == 3);
        const std::string log = readFile(dir / "child.log");
        CHECK(log.find("FAILED  test_limit_hang_target (still running after 1 s") != std::string::npos);
        CHECK(log.find("ok      test_limit_hang_target") == std::string::npos);
    }

    // ...and a run that ends in time ends as any other (status 0, its totals): the limit's thread goes with it. WOTM_NET_TEST_HANG other
    // than 1 makes no test hang
    TEST(test_limit_lets_a_run_that_ends_in_time_end_and_hangs_only_on_1)
    {
        const fs::path dir = tempDir("testlimitok");
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = g_selfPath;
        s.args = {"test_limit_hang_target"};
        s.env = {"WOTM_NET_TEST_LIMIT_S=1", "WOTM_NET_TEST_HANG=0"};
        s.dir = dir.string();
        s.log = (dir / "child.log").string();
        std::string err;
        CHECK(c.start(s, err));
        const bool ended = waitFor([&] { return !c.running(); }, 10000);
        if (!ended)
            c.stop(500);
        CHECK(ended && c.exitStatus() == 0);
        const std::string log = readFile(dir / "child.log");
        CHECK(log.find("ok      test_limit_hang_target") != std::string::npos && log.find("1 checks") == std::string::npos &&
              log.find("0 checks, 0 failure(s)") != std::string::npos);
    }

    // ---- the run in shards (main: --shard K/N, tools/test_net.sh WOTM_NET_TEST_SHARDS) ----

    // this program's test names as `args` list them (--list), one per line
    std::vector<std::string> listedTests(const std::vector<std::string> &args, const std::string &tag, int *status = nullptr)
    {
        const fs::path dir = tempDir(tag);
        wotm_net::ChildProcess c;
        wotm_net::ChildProcess::Spec s;
        s.program = g_selfPath;
        s.args = args;
        s.dir = dir.string();
        s.log = (dir / "child.log").string();
        std::string err;
        CHECK(c.start(s, err));
        if (!waitFor([&] { return !c.running(); }, 10000))
            c.stop(500);
        if (status)
            *status = c.exitStatus();
        std::vector<std::string> names;
        std::istringstream in(readFile(dir / "child.log"));
        for (std::string line; std::getline(in, line);)
            if (!line.empty())
                names.push_back(line);
        std::error_code ec;
        fs::remove_all(dir, ec);   // read: the folder goes
        return names;
    }

    // over N shards of the real list, every test runs in exactly one shard, for N from 2 to 4
    TEST(net_test_shards_list_every_test_exactly_once)
    {
        const std::vector<std::string> all = listedTests({"--list"}, "shardall");
        CHECK(all.size() == tests().size());
        for (int n = 2; n <= 4; ++n)
        {
            std::map<std::string, int> seen;
            size_t total = 0;
            for (int k = 1; k <= n; ++k)
                for (const std::string &name : listedTests({"--list", "--shard", std::to_string(k) + "/" + std::to_string(n)}, "shard"))
                    ++seen[name], ++total;
            CHECK(total == all.size() && seen.size() == all.size());
            for (const std::string &name : all)
                CHECK(seen[name] == 1);
        }
    }

    // a shard that is not K/N with 1 <= K <= N is refused (status 2), never read as "every test"
    TEST(net_test_shards_refuse_a_bad_shard)
    {
        for (const char *bad : {"0/2", "3/2", "1/0", "2", "a/b", "1/2/3", "-1/2"})
        {
            int status = -1;
            listedTests({"--list", "--shard", bad}, "shardbad", &status);
            CHECK(status == 2);
        }
        int status = -1;
        listedTests({"--list", "--shard"}, "shardbad", &status);   // no value
        CHECK(status == 2);
        // an option it does not know, --shard=1/2 included, is refused too: never read as a name filter that runs nothing and passes
        for (const char *unknown : {"--shard=1/2", "--bogus"})
        {
            status = -1;
            listedTests({unknown}, "shardbad", &status);
            CHECK(status == 2);
        }
    }
#endif

    TEST(repair_watch_tracks_new_repair_snapshot_ready_timeout_and_second_repair)
    {
        using Ev = wotm_net::RepairWatch::Event;
        wotm_net::RepairWatch w;
        CHECK(!w.waiting());
        // No repair reported yet
        CHECK(w.poll(wotm_net::MatchClient::kNoFrame, false, 100.0, 0) == Ev::None);
        CHECK(!w.waiting());
        // First repair arrives at frame 191, snapshot not yet whole -> Wait
        CHECK(w.poll(191u, false, 1000.0, 0) == Ev::Wait);
        CHECK(w.waiting());
        // Same repair frame while snapshot still arriving with progress -> None
        CHECK(w.poll(191u, false, 16000.0, 1024) == Ev::None);
        CHECK(w.poll(191u, false, 31000.0, 2048) == Ev::None);
        CHECK(w.waiting());
        // Snapshot becomes ready -> Ready once, then None for the same repairAt
        CHECK(w.poll(191u, true, 32000.0, 4096) == Ev::Ready);
        CHECK(!w.waiting());
        CHECK(w.poll(191u, true, 33000.0, 4096) == Ev::None);
        // Second repair arrives later (> 60 s) at frame 2100 and snapshot is already ready -> Ready directly
        CHECK(w.poll(2100u, true, 95000.0, 8192) == Ev::Ready);
        CHECK(!w.waiting());
        // Third repair arrives at frame 4200 and stalls past StateWaitWatch stall limit -> TimedOut
        CHECK(w.poll(4200u, false, 160000.0, 8192) == Ev::Wait);
        CHECK(w.poll(4200u, false, 160000.0 + wotm_net::StateWaitWatch::kStallMs + 1.0, 8192) == Ev::TimedOut);
        CHECK(!w.waiting());
        // Cancel clears pending wait
        CHECK(w.poll(6000u, false, 200000.0, 8192) == Ev::Wait);
        w.cancel();
        CHECK(!w.waiting());
        CHECK(w.poll(6000u, true, 201000.0, 8192) == Ev::None);
    }

    TEST(compressed_snapshot_round_trips_exact_bytes_paged_and_blobs)
    {
        wotm::rollback::Snapshot src;
        src.frame = 0;
        src.bytes.resize(32768);
        for (size_t i = 0; i < src.bytes.size(); ++i)
            src.bytes[i] = static_cast<uint8_t>((i * 131u) ^ (i >> 5));
        src.ends = {12000u, 32768u};
        src.pagedRanges = {{0x0u, 0x40000u}, {0x100000u, 0x110000u}};
        src.paged.assign(0x50000u, 0u);
        for (size_t i = 0; i < 4096; ++i)
            src.paged[i * 17u] = static_cast<uint8_t>(i & 0xFFu);
        auto blob = std::make_shared<std::vector<uint8_t>>(std::vector<uint8_t>{1, 2, 3, 4, 5});
        src.blobs.push_back(blob);

        wotm_net::CompressedSnapshot packed;
        CHECK(packed.empty());
        CHECK(packed.pack(src));
        CHECK(!packed.empty());
        CHECK(packed.compressedBytes() < src.bytes.size() + src.paged.size());

        wotm::rollback::Snapshot dst;
        CHECK(packed.unpack(dst));
        CHECK(dst.frame == src.frame);
        CHECK(dst.ends == src.ends);
        CHECK(dst.pagedRanges == src.pagedRanges);
        CHECK(dst.bytes == src.bytes);
        CHECK(dst.paged == src.paged);
        CHECK(dst.blobs.size() == 1u && dst.blobs[0] == blob);
    }

    TEST(parse_desync_frames_handles_single_multiple_and_empty)
    {
        CHECK(wotm_net::parseDesyncFrames(nullptr).empty());
        CHECK(wotm_net::parseDesyncFrames("").empty());
        const auto one = wotm_net::parseDesyncFrames("180");
        CHECK(one.size() == 1u && one[0] == 180u);
        const auto two = wotm_net::parseDesyncFrames("450, 180, 180, foo, 600");
        CHECK(two.size() == 3u && two[0] == 180u && two[1] == 450u && two[2] == 600u);
    }

    TEST(repair_client_keeps_inputs_past_256_frames_while_waiting_for_repair_snapshot)
    {
        // A member that received Repair must not let waitFrame discard sealed inputs >= stateFrame while the snapshot is in flight
        // (even if the transfer takes > 256 frames), so once it restores stateFrame it can catch up from sealed inputs cleanly.
        RepairFight f;
        const uint32_t snapFrame = f.stateForBia();
        // Advance > 270 frames while repair is pending (waitFrame would normally discardBefore(frame - 256))
        const uint32_t target = snapFrame + 280u;
        CHECK(waitFor([&] { return f.bia->frame >= target; }, 15000));
        // Sealed non-idle input of Ana (seat 0) for snapFrame must still be intact in Bia's timeline (not discarded to neutral)
        const auto copyInputs = f.copy->inputsOf(snapFrame);
        CHECK(!copyInputs.empty());
        PadState got;
        CHECK(f.bia->client.arrived(0, snapFrame, got));
        CHECK(got.buttons == copyInputs[0].buttons && got.lx == copyInputs[0].lx);
        CHECK(got.buttons != PadState{}.buttons || got.lx != PadState{}.lx);
        f.bia->wrongFrom = MatchClient::kNoFrame;
        f.bia->client.restored(snapFrame);
        f.bia->client.repaired(snapFrame);
        CHECK(waitFor([&] { return f.copy->frame > target + 90u; }, 10000));
        CHECK(f.bia->client.status() == MatchClient::Status::Running);
    }

    // InputTimeline::keptFrom tracks discarded frames, and a repair arriving while an existing transfer is > 256 frames old
    // must trigger a fresh transfer so the member does not run catch-up on discarded neutral inputs and get taken out.
    TEST(repair_sharing_stale_transfer_starts_fresh_transfer_and_succeeds)
    {
        wotm_net::InputTimeline tl(2, 2);
        for (uint32_t f = 2; f < 400; ++f)
        {
            tl.set(0, f, pressed(1));
            tl.set(1, f, pressed(2));
        }
        CHECK(tl.keptFrom() == 0u);
        tl.discardBefore(300u);
        CHECK(tl.keptFrom() == 300u);

        RepairFight f([](ServerConfig &c) {
            c.snapshotTimeoutMs = 30000;
            c.repairLoadMs = 15000;
        });
        // Pause copy donor answers and join a slow joiner so an active transfer sits open past 256 frames
        f.copy->answerAsks = false;
        LineSocket jline;
        CHECK(joinWorld(jline, f.cfg.port, "Cy", 4) == "JOINED WRLD");
        const auto jmatch = p::keyValues(p::words(readUntil(jline, "MATCH")));
        auto cy = std::make_unique<WorldMember>();
        cy->joiner = true;
        std::string err;
        CHECK(cy->client.start(joinerConfig(f.cfg, jmatch), err) && waitStartedRunning(cy->client, 5000));
        CHECK(waitFor([&] { return f.copy->client.snapshotAsked() != MatchClient::kNoFrame; }, 10000));
        const uint32_t oldAsked = f.copy->client.snapshotAsked();

        // Advance > 270 frames so Bia's waitFrame discards inputs before oldAsked
        CHECK(waitFor([&] { return f.bia->frame > oldAsked + 270u && f.copy->frame > oldAsked + 270u; }, 20000));
        CHECK(!f.bia->client.inputsKeptFrom(oldAsked));

        // Now Bia desyncs and copy answers fresh asks: server must start a fresh transfer instead of reusing oldAsked
        f.copy->answerAsks = true;
        const uint32_t snapFrame = f.stateForBia();
        CHECK(snapFrame > oldAsked + 180u);
        CHECK(f.bia->client.inputsKeptFrom(snapFrame));
        f.bia->wrongFrom = MatchClient::kNoFrame;
        f.bia->client.restored(snapFrame);
        f.bia->client.repaired(snapFrame);
        CHECK(waitFor([&] { return f.copy->frame > snapFrame + 90u; }, 10000));
        CHECK(f.bia->client.status() == MatchClient::Status::Running && !f.ana->failed && !f.copy->failed);
    }

    // cancelRepair clears repairPending_ (on demotion or stayThin) so waitFrame resumes discarding old inputs instead of leaking forever
    TEST(repair_client_cancel_repair_resumes_input_discard)
    {
        RepairFight f([](ServerConfig &c) { c.repairLoadMs = 20000; });
        const uint32_t snapFrame = f.stateForBia();
        const uint32_t target1 = snapFrame + 280u;
        CHECK(waitFor([&] { return f.bia->frame >= target1; }, 15000));
        CHECK(f.bia->client.inputsKeptFrom(snapFrame));
        f.bia->client.cancelRepair();
        const uint32_t target2 = target1 + 16u;
        CHECK(waitFor([&] { return f.bia->frame >= target2; }, 10000));
        CHECK(!f.bia->client.inputsKeptFrom(snapFrame));
    }
}

// wotm_net_test [part of a name]: runs every test, or only the ones whose name contains that text
// --shard K/N: "K/N" with 1 <= K <= N, digits only; false for anything else
static bool parseShard(const std::string &text, int &k, int &n)
{
    const size_t slash = text.find('/');
    const auto digits = [](const std::string &d) { return !d.empty() && d.size() <= 4 && d.find_first_not_of("0123456789") == std::string::npos; };
    if (slash == std::string::npos || !digits(text.substr(0, slash)) || !digits(text.substr(slash + 1)))
        return false;
    k = std::atoi(text.substr(0, slash).c_str()), n = std::atoi(text.substr(slash + 1).c_str());
    return n >= 1 && k >= 1 && k <= n;
}

// Usage: wotm_net_test [--list] [--shard K/N] [<part of a test name>]. --shard K/N runs the tests whose place in the list (from 0) is
// K - 1 modulo N, so N shards run every test exactly once (tools/test_net.sh runs them side by side); --list prints the names it would run
int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // every line goes out immediately: a hung test shows where it stopped
    std::string only;
    bool list = false;
    int shardK = 1, shardN = 1;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--list")
            list = true;
        else if (a == "--shard")
        {
            if (i + 1 >= argc || !parseShard(argv[++i], shardK, shardN))
            {
                std::fprintf(stderr, "--shard takes K/N with 1 <= K <= N\n");
                return 2;
            }
        }
        else if (a.rfind("--", 0) == 0)
        {
            std::fprintf(stderr, "unknown option %s (usage: wotm_net_test [--list] [--shard K/N] [<part of a test name>])\n", a.c_str());
            return 2;
        }
        else
            only = a;
    }
    g_selfPath = selfPath(argv[0]);
    const char *limitEnv = std::getenv("WOTM_NET_TEST_LIMIT_S");
    TestLimit limit(limitEnv && std::atoi(limitEnv) > 0 ? std::atoi(limitEnv) : 600);
    size_t index = 0, ran = 0;
    for (const Test &t : tests())
    {
        if (static_cast<int>(index++ % static_cast<size_t>(shardN)) != shardK - 1)
            continue;
        if (!only.empty() && std::string(t.name).find(only) == std::string::npos)
            continue;
        if (list)
        {
            std::printf("%s\n", t.name);
            continue;
        }
        ++ran;
        const int before = g_failures;
        g_testName = t.name;
        TestLog::get().clear();
        limit.begin(t.name);
        try
        {
            t.run();
        }
        catch (const std::exception &e)   // an exception is a test failure, never an abort (which leaves the process stuck in the error report)
        {
            ++g_failures;
            std::printf("  EXCEPTION %s\n", e.what());
        }
        limit.end();
        if (g_failures != before)
            TestLog::get().print();
        std::printf("%s %s\n", g_failures == before ? "ok     " : "FAILED ", t.name);
    }
    if (list)
        return 0;
    std::printf("%zu test(s) run\n", ran);   // tools/test_net.sh adds the shards' up against --list
    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
