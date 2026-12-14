// ABOUTME: WOTM_ANIMPROF=1: times the game's own animation, particle and debris code per frame, what a thin client run as a puppet would
// ABOUTME: run (docs/investigacoes/2026-12-10/game-state-stream, step 1). Included by wotm_overrides.cpp; the timers wrap the game's functions.
// Each part is the wall time inside the game's function, its callees included, outermost calls only: the bone evaluation per
// skinned object (animationProcessActiveTree), the animation players' advance (AnimPlayer::UpdateAnimations), the particles' update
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
    unsigned g_calls[kParts] = {}, g_frames = 0;
    int g_depth[kParts] = {};

    double nowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    void report()
    {
        static const char *const kNames[kParts] = {"bone evaluation", "animation advance", "particles", "debris", "draw traversal (hier)",
                                                   "logic (TheGame::Update)"};
        std::string line;
        char part[96];
        for (int p = 0; p < kParts; ++p)
        {
            std::snprintf(part, sizeof part, "%s%s %.3f ms (%.1f calls)", p ? ", " : "", kNames[p], g_ms[p] / g_frames,
                          static_cast<double>(g_calls[p]) / g_frames);
            line += part;
            g_ms[p] = 0, g_calls[p] = 0;
        }
        std::fprintf(stderr, "[animprof] per frame over %u frames: %s\n", g_frames, line.c_str());
        g_frames = 0;
    }

    template <int I> void timed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        Probe &pr = g_probes[I];
        const bool outer = g_depth[pr.part]++ == 0;
        const double t0 = outer ? nowMs() : 0.0;
        pr.orig(rdram, ctx, runtime);
        --g_depth[pr.part];
        if (outer)
            g_ms[pr.part] += nowMs() - t0, ++g_calls[pr.part];
        if (pr.part == kParticles && outer && ++g_frames == 300u)
            report();
    }

    template <int I> void installOne(PS2Runtime &runtime)
    {
        if constexpr (I < kProbes)
        {
            if ((g_probes[I].orig = runtime.lookupFunction(g_probes[I].addr)))
                runtime.registerFunction(g_probes[I].addr, &timed<I>);
            installOne<I + 1>(runtime);
        }
    }

    // last of the installs: each timer wraps whatever hook the function already has
    void install(PS2Runtime &runtime)
    {
        if (const char *e = std::getenv("WOTM_ANIMPROF"); !e || e[0] != '1')
            return;
        installOne<0>(runtime);
        std::fprintf(stderr, "[animprof] timing the game's animation, particle and debris code (WOTM_ANIMPROF)\n");
    }
}
