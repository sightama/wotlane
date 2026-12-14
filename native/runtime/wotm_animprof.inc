// ABOUTME: WOTM_ANIMPROF=1 or 2: times the game's own animation, particle and debris code per frame, what a thin client run as a puppet
// ABOUTME: would run (docs/investigacoes/2026-12-10/game-state-stream, step 1). Included by wotm_overrides.cpp; the timers wrap the game's functions.
// Each part is the wall time inside the game's function, its callees included, outermost calls only: the animation players' advance
// (AnimPlayer::UpdateAnimations; with WOTM_ANIMPROF=2 also the curve and blend evaluation inside it, animationProcessActiveTree), the
// bone palettes being built later in hier's skeleton nodes, the particles' update
// (particleMove), the debris' (Debris::update, RigidDebris::update); for scale, natively, the game's whole draw traversal (hier) and its
// logic (TheGame::Update). The browser build times only the parts: hier and TheGame::Update wait for the next frame inside them, which
// a host function around them cannot do there (the page's own work per frame is the scale: drawbench.mjs). particleMove runs once a
// frame; every 300 of them an [animprof] line gives each part's milliseconds and calls per frame.
// tools/browser_mp_test/drawbench.mjs --show animprof prints it per round in a browser.

namespace wotm_animprof
{
    enum Part
    {
        kAnimEval,
        kAnimAdvance,
        kParticles,
        kDebris,
        kHier,
        kUpdate,
        kParts
    };
    struct Probe
    {
        uint32_t addr;
        Part part;
        PS2Runtime::RecompiledFunction orig;
    };
    Probe g_probes[] = {
        {wotm::fn::animationProcessActiveTree__FP9_hierheadP17_animCharInstance, kAnimEval, nullptr},
        {wotm::fn::UpdateAnimations__10AnimPlayer, kAnimAdvance, nullptr},
        {wotm::fn::particleMove__Fv, kParticles, nullptr},
        {wotm::fn::update__6Debris, kDebris, nullptr},
        {wotm::fn::update__11RigidDebris, kDebris, nullptr},
#ifndef __EMSCRIPTEN__
        {wotm::fn::hier__Fii, kHier, nullptr},
        {wotm::fn::Update__7TheGame, kUpdate, nullptr},
#endif
    };
    constexpr int kProbes = sizeof g_probes / sizeof g_probes[0];
    double g_ms[kParts] = {};
    unsigned g_calls[kParts] = {}, g_escaped[kParts] = {}, g_frames = 0;
    int g_depth[kParts] = {};
    bool g_probed[kParts] = {}, g_detail = false;
    double g_lastFrameMs = 0;   // the last particleMove: a fight frame

    double nowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    void report()
    {
        static const char *const kNames[kParts] = {"curve and blend evaluation", "animation advance", "particles", "debris",
                                                   "draw traversal (hier, the bone palettes included)", "logic (TheGame::Update)"};
        std::string line;
        char part[160];
        for (int p = 0; p < kParts; ++p)
        {
            if (!g_probed[p])
                continue;
            std::snprintf(part, sizeof part, "%s%s %.3f ms (%.1f calls", line.empty() ? "" : ", ", kNames[p], g_ms[p] / g_frames,
                          static_cast<double>(g_calls[p]) / g_frames);
            line += part;
            if (g_escaped[p])
                std::snprintf(part, sizeof part, ", %u left before returning", g_escaped[p]), line += part;
            line += ')';
            g_ms[p] = 0, g_calls[p] = 0, g_escaped[p] = 0;
        }
        std::fprintf(stderr, "[animprof] per frame over %u frames: %s\n", g_frames, line.c_str());
        g_frames = 0;
    }

    // A call that leaves before it returns (a checkpoint or a thread switch: the scheduler resumes it later outside this timer) is
    // counted with the time it had, and named in the report, which then reads as a lower bound for that part
    template <int I> void timed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        Probe &pr = g_probes[I];
        const uint32_t ra = GPR_U32(ctx, 31);
        const bool outer = g_depth[pr.part]++ == 0;
        const double t0 = outer ? nowMs() : 0.0;
        if (pr.part == kParticles && outer)
        {
            // a fight frame: after a second without one (menus, a load, the fight's start) the counts start over, so a report
            // holds only fight frames
            if (t0 - g_lastFrameMs > 1000.0)
            {
                for (int p = 0; p < kParts; ++p)
                    g_ms[p] = 0, g_calls[p] = 0, g_escaped[p] = 0;
                g_frames = 0;
            }
            g_lastFrameMs = t0;
        }
        pr.orig(rdram, ctx, runtime);
        --g_depth[pr.part];
        if (outer)
        {
            g_ms[pr.part] += nowMs() - t0, ++g_calls[pr.part];
            if (ctx->pc != ra)
                ++g_escaped[pr.part];
        }
        if (pr.part == kParticles && outer && ++g_frames == 300u)
            report();
    }

    template <int I> void installOne(PS2Runtime &runtime)
    {
        if constexpr (I < kProbes)
        {
            // the curve and blend evaluation runs inside the advance, a few hundred times a frame: timed only on asking
            // (WOTM_ANIMPROF=2), its timers' own cost then counted in the advance
            const bool wanted = g_probes[I].part != kAnimEval || g_detail;
            if (wanted && (g_probes[I].orig = runtime.lookupFunction(g_probes[I].addr)))
                runtime.registerFunction(g_probes[I].addr, &timed<I>), g_probed[g_probes[I].part] = true;
            installOne<I + 1>(runtime);
        }
    }

    // last of the installs: each timer wraps whatever hook the function already has
    void install(PS2Runtime &runtime)
    {
        const char *e = std::getenv("WOTM_ANIMPROF");
        if (!e || (e[0] != '1' && e[0] != '2'))
            return;
        g_detail = e[0] == '2';
        installOne<0>(runtime);
        std::fprintf(stderr, "[animprof] timing the game's animation, particle and debris code (WOTM_ANIMPROF)\n");
    }
}
