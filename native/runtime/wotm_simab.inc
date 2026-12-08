// ABOUTME: WOTM_SIMAB: times two equivalent ways of running one part of the game against each other in one fixed-step run, alternating every
// ABOUTME: frame and logging each one's game-thread CPU time per frame. Included by wotm_overrides.cpp; called at the frame boundary.
// WOTM_SIMAB=vu0: the arithmetic (old: every operand normalized, vu0base; new: an operand the generator proved normalized taken as it
// is, vu0fast). WOTM_SIMAB=wrap: the VU0 wrapper (old: the whole VU1State cleared before the registers are copied in; new: only the
// copy). WOTM_SIMAB=snd: a frame no one hears (old: its sound mixed and thrown away; new: the sound engine only advanced).
// WOTM_SIMAB=regs: where a VU0 program runs (old: on a VU1State the context's registers are copied into and back out of; new: on the
// context's registers, wotmVu0NativeLookupRegs).
// Either pair leaves the same bits, so they can alternate frame by frame inside one game: other load on the machine hits both alike. Every 600 played frames a [simab]
// line gives each path's mean per played and per redone frame (a rollback's or the synctest's) and the mean difference of consecutive
// old/new pairs of played frames with its spread. tools/simspeed.sh runs it.

namespace wotm_simab
{
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(__EMSCRIPTEN__)
    constexpr const char *kClock = "thread CPU";
#else
    constexpr const char *kClock = "wall time";
#endif

    // the game thread's CPU time, so other load on the machine doesn't count (wall time where there is no per-thread clock)
    double threadCpuMs()
    {
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(__EMSCRIPTEN__)
        timespec ts{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
#else
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
    }

    // what alternates: "vu0" (the arithmetic paths), "wrap" (the wrapper clearing the state before its copy, old, or only copying,
    // new), "snd" (an unheard frame's sound mixed, old, or only advanced, new), "regs" (a VU0 program on a VU1State copy, old, or on
    // the context's registers, new), or nullptr (off)
    const char *what()
    {
        static const char *const s_what = []() -> const char * {
            const char *e = std::getenv("WOTM_SIMAB");
            if (!e)
                return nullptr;
            if (std::strcmp(e, "vu0") == 0)
            {
                // either mode picks the copy the VU0 lookup returns over the old arm's, so both arms would time the same code
                if (std::getenv("WOTM_VU0_EXACT") || std::getenv("WOTM_VU0AB"))
                    std::fprintf(stderr, "[simab] WARNING: WOTM_VU0_EXACT or WOTM_VU0AB is set: old and new run the same copy, the "
                                         "difference measures nothing\n");
                return "vu0";
            }
            if (std::strcmp(e, "wrap") == 0)
                return "wrap";
            if (std::strcmp(e, "snd") == 0)
                return "snd";
            if (std::strcmp(e, "regs") == 0)
                return "regs";
            std::fprintf(stderr, "[simab] WOTM_SIMAB=%s: expected vu0, wrap, snd or regs; off\n", e);
            return nullptr;
        }();
        return s_what;
    }

    bool on()
    {
        return what() != nullptr;
    }

    struct Stats
    {
        uint64_t frames[2][2] = {};   // [redone][new]
        double ms[2][2] = {};
        uint64_t pairs = 0;
        double sumDiff = 0, sumDiff2 = 0;
    } g_stats;
    bool g_new = false;          // the path the frame being computed runs
    double g_start = -1.0;       // thread CPU time when it started
    double g_oldPlayed = -1.0;   // the last played frame's time, when it ran the old path and waits for its pair
    uint64_t g_played = 0;

    void log()
    {
        const Stats &s = g_stats;
        const auto mean = [&](int redone, int v) { return s.frames[redone][v] ? s.ms[redone][v] / s.frames[redone][v] : 0.0; };
        const double n = (double)s.pairs, meanDiff = n > 0 ? s.sumDiff / n : 0.0;
        const double sd = n > 1 ? std::sqrt(std::max(0.0, (s.sumDiff2 - n * meanDiff * meanDiff) / (n - 1))) : 0.0;
        std::fprintf(stderr, "[simab] %s, %llu played frames: old %.3f ms, new %.3f ms; %llu pairs, new - old %.3f ms (sd %.3f, se %.4f); "
                             "redone frames: old %.3f ms (%llu), new %.3f ms (%llu) (%s per frame)\n",
                     what(), (unsigned long long)g_played, mean(0, 0), mean(0, 1), (unsigned long long)s.pairs, meanDiff, sd,
                     n > 0 ? sd / std::sqrt(n) : 0.0, mean(1, 0), (unsigned long long)s.frames[1][0], mean(1, 1),
                     (unsigned long long)s.frames[1][1], kClock);
    }

    // At the frame boundary, before anything else of it: the frame just computed ends
    void frameEnd(bool redone)
    {
        if (!on() || g_start < 0)
            return;
        const double ms = threadCpuMs() - g_start;
        g_start = -1.0;
        const int r = redone ? 1 : 0, v = g_new ? 1 : 0;
        ++g_stats.frames[r][v];
        g_stats.ms[r][v] += ms;
        if (redone)
            return;
        if (!g_new)
            g_oldPlayed = ms;
        else if (g_oldPlayed >= 0)
        {
            const double d = ms - g_oldPlayed;
            ++g_stats.pairs;
            g_stats.sumDiff += d;
            g_stats.sumDiff2 += d * d;
            g_oldPlayed = -1.0;
        }
        if (++g_played % 600 == 0)
            log();
    }

    // At the frame boundary, after the rollback and drop-in work and before wotm_sync::frame, so the window takes in the frame's sound
    // and hash: the next frame starts, with the path its played-frame count gives (a rollback's redone frames run the path of the played
    // frame that follows them)
    void frameStart()
    {
        if (!on())
            return;
        g_new = (g_played & 1u) != 0;
        if (std::strcmp(what(), "wrap") == 0)
            g_wotmVu0ClearState = !g_new;
        else if (std::strcmp(what(), "snd") == 0)
            wotmSoundMixUnheard(!g_new);
        else if (std::strcmp(what(), "regs") == 0)
            g_wotmVu0CopyState = !g_new;
        else
            wotmVu0UseBase(!g_new);
        g_start = threadCpuMs();
    }
}
