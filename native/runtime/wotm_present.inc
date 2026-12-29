// ABOUTME: The present (wotmDrawNative): draws the captured frame natively, the overlays and the debug menu, once per
// ABOUTME: window frame; included by wotm_live.inc (presentation: changing it keeps the simulation id).
double wotmThreadCpuMs();   // ps2_hostprof.cpp: CPU time of the current thread (user + kernel)
bool wotmPropTexture(uint32_t texId, std::string &host, std::string &mod, std::string &rel);   // wotm_levelpatch.inc: prop own-texture PNG

static bool wotmDrawNative(const uint8_t *rdram)
{
    static wotm_live::State S;
    if (wotm_live::g_replayFresh)
    {
        wotm_live::g_replayFresh = false;
        S.scene.invalidate();
        for (RenderTexture2D &r : S.rts)
            if (r.id != 0)
                UnloadRenderTexture(r);
        for (RenderTexture2D &r : S.vrts)
            if (r.id != 0)
                UnloadRenderTexture(r);
        S.ms.release();
        for (wotm::msaa::Target &t : S.vms)
            t.release();
        S.~State();
        new (&S) wotm_live::State();
    }
    wotm_live::g_state = &S;
    S.scene.movieTexture = []() -> unsigned {   // menu object with texId 999
#ifdef WOTM_HAVE_FMV
        if (const unsigned id = wotm::fmv::Player::get().screenTexture()) return id;
#endif
        return wotm_live::g_localCollect && wotm_live::g_replayMovieTex ? wotm_live::g_replayMovieTex() : 0u;
    };
    S.scene.screenTexture = []() { return S.rts[S.cur ^ 1].texture.id; };   // texId 0: previous frame
    S.scene.propTexture = wotmPropTexture;
    // native frame: renderHeight tall (WOTM_RES) at the screen aspect ratio (wotm_live::viewAspect); the GS screen is the central 4:3 strip
    const int RH = wotm_live::renderHeight(), RW = static_cast<int>(std::lround(RH * wotm_live::viewAspect()));
    S.scene.wide = static_cast<float>(RW) / (RH * 4.f / 3.f);
    {   // one line when the frame or the window changes size
        static int lastRW = 0, lastRH = 0, lastSW = 0, lastSH = 0;
        const int sw = GetScreenWidth(), sh = GetScreenHeight();
        if (RW != lastRW || RH != lastRH || sw != lastSW || sh != lastSH)
        {
            lastRW = RW; lastRH = RH; lastSW = sw; lastSH = sh;
            std::fprintf(stderr, "[native] frame %dx%d, window %dx%d (%s; WOTM_RES, WOTM_FULLSCREEN)\n", RW, RH, sw, sh,
                         IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) ? "fullscreen" : "windowed");
        }
    }
    wotm_live::Capture &cap = wotm_live::capture();
    cap.wide.store(S.scene.wide, std::memory_order_relaxed);
    cap.on.store(true, std::memory_order_relaxed);
#ifdef _WIN32
    static bool filterInstalled = false;
    if (!filterInstalled)
    {
        filterInstalled = true;
        wotm_live::SetUnhandledExceptionFilter(wotm_live::crashFilter);
    }
#else
    static bool handlerInstalled = false;
    if (!handlerInstalled)
    {
        handlerInstalled = true;
        wotm_live::installCrashHandler();
    }
#endif
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    // Stage load (g_loadFreeze): repeats the last frame drawn (S.rts[S.cur], untouched) with the Shell::FadeScreen fade on top,
    // in the other buffer; no snapshot and no resource swap until rtMain starts.
    if (wotm_live::g_loadFreeze.load(std::memory_order_relaxed) && !wotm_live::g_localCollect && S.rts[S.cur].id != 0)
    {
        {
            std::lock_guard<std::mutex> lk(cap.m);
            cap.drop();
        }
        const RenderTexture2D &base = S.rts[S.cur];
        RenderTexture2D &out = S.rts[S.cur ^ 1];
        if (out.id != 0 && (out.texture.width != base.texture.width || out.texture.height != base.texture.height))
        {
            UnloadRenderTexture(out);
            out = RenderTexture2D{};
        }
        if (out.id == 0)
        {
            out = LoadRenderTexture(base.texture.width, base.texture.height);
            SetTextureFilter(out.texture, TEXTURE_FILTER_BILINEAR);
            SetTextureWrap(out.texture, TEXTURE_WRAP_CLAMP);
        }
        const float bw = static_cast<float>(base.texture.width), bh = static_cast<float>(base.texture.height);
        BeginTextureMode(out);
        rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
        BeginBlendMode(BLEND_CUSTOM);
        DrawTexturePro(base.texture, Rectangle{0.f, 0.f, bw, -bh}, Rectangle{0.f, 0.f, bw, bh}, Vector2{0.f, 0.f}, 0.f, WHITE);
        EndBlendMode();
        S.scene.screenRects.clear();
        if (wotm::ScreenRect r{}; wotm_live::shellFadeRect(r))
            S.scene.screenRects.push_back(r);
        S.scene.drawScreenRects(bw, bh);
        EndTextureMode();
        const float sw = static_cast<float>(GetScreenWidth()), sh = static_cast<float>(GetScreenHeight());
        const float k = std::min(sw / bw, sh / bh);
        rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
        BeginBlendMode(BLEND_CUSTOM);
        DrawTexturePro(out.texture, Rectangle{0.f, 0.f, bw, -bh}, Rectangle{(sw - bw * k) * 0.5f, (sh - bh * k) * 0.5f, bw * k, bh * k},
                       Vector2{0.f, 0.f}, 0.f, WHITE);
        EndBlendMode();
        return true;
    }
    const uint32_t wc = ram.u32(wotm::addr::world);
    if (!ram.ok(wc, 0x40) || !ram.ok(ram.u32(wc)))
        return false;

    const uint32_t sig = wotm_live::levelSignature(ram);
    if (sig != S.levelSig)
    {
        S.scene.invalidate();
        S.levelSig = sig;
        S.rtxChosen = false;
        S.snap = wotm::Snapshot{};
        S.prev = wotm::Snapshot{};
        S.prev2 = wotm::Snapshot{};
    }
    // New game frame: the snapshot captured on the EE thread (wotmCaptureFrame). In replay (--vu1cmp) no game is running and the
    // snapshot's RAM is fixed: collection happens right here. The following draws repeat the snapshot.
    wotm::Snapshot sn;
    uint32_t takenFrame = 0;   // input latency (wotm_latency.hpp): the game frame of a snapshot taken from the capture
    bool haveTakenFrame = false;
    bool fresh = false;   // new snapshot in this present (redraw, below)
    if (wotm_live::g_localCollect)
    {
        const uint32_t gNow = ram.u32(wotm::sym::g_frame);
        if (!S.snap.valid || gNow != S.snap.g)
        {
            wotm_live::g_stage = "collect";
            S.scene.collect(ram);
            sn = S.scene.takeSnapshot(ram, gNow);
        }
    }
    else
    {
        std::lock_guard<std::mutex> lk(cap.m);
        if (cap.fresh)
        {
            sn = std::move(cap.snap);
            cap.fresh = false;
            haveTakenFrame = wotm::latency::tracker().newest(takenFrame);   // input latency: the frame this snapshot is
        }
    }
    if (sn.valid)
    {
        // No real stage (loading, empty screen): the GS frame stays. With a dialog in the high-priority list (McBackground frame:
        // "save?", save list) it counts even with the stage almost empty: in Tsunopolis, after the flying saucer takes the
        // monster in the final cutscene, 18 items remain and the save question came out all black.
        // The count includes what collect culled by view (Snapshot::culled): looking out into space on the UFO, or with the camera
        // pressed against a wall, fewer than 20 visible items remained and the whole fight (HUD included) went black.
        if ((sn.items.size() + sn.culled < 20 && sn.hp.empty()) || !sn.cam.ok)
        {
            S.snap = wotm::Snapshot{};
            return false;
        }
        {
            // level + monsters: names and palette bases come from fileStatus (idempotent; only reloads when they change)
            std::string log;
            wotm_live::g_stage = "loadResources";
            if (S.scene.isoPath.empty())
                S.scene.isoPath = PS2Runtime::getIoPaths().cdImage.string();   // the stage and monster .RTX files when no extracted disc has them
            S.rtxChosen = S.scene.loadResources(ram, "", &log);
            if (!log.empty() && log != S.rtxPath)
            {
                S.rtxPath = log;
                std::fprintf(stderr, "[native] resources: %s\n", log.c_str());
                wotmBootDone("stage on screen");
                wotmSoundStageOnScreen();
            }
        }
        S.prev2 = std::move(S.prev);   // interpolation's P and A
        S.prev2.fxRam.reset();         // returns the particle copy to the pool (Particles::shadowRam)
        for (auto &vs : S.prev2.views)
            if (vs)
                vs.reset();
        S.prev2.chase.reset();
        S.prev = std::move(S.snap);
        S.snap = std::move(sn);
        if (haveTakenFrame)
            wotm::latency::tracker().taken(takenFrame);
        fresh = true;
        if (wotm_live::g_speedupActive.load(std::memory_order_acquire))
            S.interpHaveO = false;
        else if (S.snap.hostT > 0.0)
        {
            // display clock: O = hostT - fields * period, filtered (the capture varies a few ms with the EE's work in the frame)
            const double target = S.snap.hostT - double(S.snap.fields) * wotm_live::kFieldSec;
            if (!S.interpHaveO || std::fabs(target - S.interpO) > 2.0 * wotm_live::kFieldSec)
                S.interpO = target;
            else
                S.interpO += 0.05 * (target - S.interpO);
            S.interpHaveO = true;
        }
    }
    // Free camera with the game paused (F7): the capture's collection culled against the frozen view. With the EE thread stopped RAM
    // doesn't change, so the present collects again, once per paused frame, without culling (the rest of the snapshot stays the same).
    {
        static uint32_t uncullG = ~0u;
        if (S.snap.valid && (g_wotmFreeCam.load(std::memory_order_relaxed) || wotmPhotoActive()) && wotmPaused() && S.snap.g != uncullG)
        {
            uncullG = S.snap.g;
            static wotm::Scene rc;
            rc.wide = cap.wide.load(std::memory_order_relaxed);
            rc.fovCull = false;
            rc.fx.fovCull = false;
            rc.fx.frameGate = false;   // the stopped RAM is the captured frame's, which had a particleDraw
            wotm_live::g_stage = "collect (free camera)";
            rc.collect(ram);
            wotm::Snapshot un = rc.takeSnapshot(ram, S.snap.g);
            un.screenRects = S.snap.screenRects;
            un.screenPolys = S.snap.screenPolys;
            un.flares = S.snap.flares;
            un.anchors = S.snap.anchors;
            un.cam = S.snap.cam;
            S.snap = std::move(un);
            fresh = true;
        }
    }
    if (!S.snap.valid)
        return false;
    if (!S.snap.cam.ok)
        return false;
    // paused free camera: the show already gets the pose (back-face eye, fog, sprites), and the scene drops what follows the game camera
    // photo mode (F9, L3 + R3) takes the place of the debug free camera while it's on
    wotm_mapedit_view::update(S.snap.cam);   // map editor: turns the free camera on while it's open
    wotmLevelReloadKeys();                   // offline F10 level reload when the map editor is not enabled
    wotm_freecam::View freeView = wotm_photo::update(S.snap.cam);
    if (!freeView.on)
        freeView = wotm_freecam::update(S.snap.cam);
    wotmFreeCamLegend(freeView);   // F5: controls in the icon legend
    const wotm::GameCamera gameCam = S.snap.cam;
    if (freeView.override)
        S.snap.cam = wotm_freecam::camera(gameCam, freeView.pose, freeView.zoom);
    const wotm::GameCamera freeCam = S.snap.cam;
    // WOTM_NOHUD=1: never any HUD or game text, like photo mode with the HUD hidden (stage shots with WOTM_SHOTS)
    static const bool noHud = [] { const char *e = std::getenv("WOTM_NOHUD"); return e && e[0] == '1'; }();
    // HIDE HUD option (wotm_settings.hpp): the same cut, only while the fight runs; at the pause (displayDialog a moment ago) and outside
    // the fight the text stays
    const bool hudSetting = wotm::settings::on(wotm::settings::HideHud) && !wotm_training::windowsHidden();
    const bool photoHide = (freeView.override && freeView.photo && freeView.hideHud) || noHud || hudSetting;
    // Redraw: only with a new game frame (or a new free-camera snapshot), a changing Shell::FadeScreen fade, a paused free camera
    // or a resized window; when stuck without a new frame (pause, loops without capture) it goes back to redrawing at ~60/s. On the other
    // presents (monitor above 60 Hz, initPresentRate) the last image is just re-presented: the cost stays at 60's and texId 0
    // (previous frame, environment map/CLOAK) keeps being the previous drawing, not a copy of the same frame.
    const double nowT = GetTime();
    static double lastFreshT = 0.0, lastRenderT = 0.0;
    static long s_renders = 0, s_blends = 0;   // redraws and, of those, the ones blended by interpolation (PS2X_STATS, [native] line)
    static bool s_lastBlend = false;   // the last redraw blended (the browser's PaceGuard)
    static double s_drawMs[5] = {}, s_drawCpu[5] = {};   // redraws with 1 to 4 views since the last [native] line: wall time and thread CPU
    static long s_drawN[5] = {};
    int nViews = 1;
    if (fresh)
        lastFreshT = nowT;
    wotm::ScreenRect fadeNow{};
    const bool hasFade = wotm_live::shellFadeRect(fadeNow);
    static wotm::ScreenRect lastFade{};
    static bool lastHasFade = false;
    const bool fadeChanged = hasFade != lastHasFade || (hasFade && std::memcmp(&fadeNow, &lastFade, offsetof(wotm::ScreenRect, underText)) != 0);
    const RenderTexture2D &shown = S.rts[S.cur];
    const bool sizeOk = shown.id != 0 && shown.texture.width == RW && shown.texture.height == RH;
    // WOTM_INTERP=redraw: redraws on every present (interpolation stage 0: measures the cost of redrawing at the monitor rate)
    static const bool s_redrawAll = [] {
        const char *e = std::getenv("WOTM_INTERP");
        return e && std::strstr(e, "redraw") != nullptr;
    }();
    // Frame interpolation (INTERPOLATE FRAMES option, on by default; NATIVO.md, "Presentation rate"): with the
    // present above 60 Hz (or up to 60 with the game at 30: slowGame), each present draws the blend of A (S.prev) and B
    // (S.snap) at instant D of the display clock, one game frame
    // behind the newest (plus a margin, so a late capture still arrives before alpha hits 1). With no new frame the
    // alpha stops at 1 (B; no extrapolation). Off for: replay, free camera or photo, pause, A without a timestamp, a gap in fields or in the
    // clock (dialog, load), and in training with spheres or outlines (drawn with B's pose).
    float alpha = 1.f;
    bool interpOn = false, interpOld = false;   // interpOld: the pair is (P, A), not (A, B)
    {
        static const float fixedAlpha = [] { const char *e = std::getenv("WOTM_INTERP_ALPHA"); return e && *e ? std::clamp(float(std::atof(e)), 0.f, 1.f) : -1.f; }();
        static const double marginSec = [] { const char *e = std::getenv("WOTM_INTERP_DELAY"); return (e && *e ? std::atof(e) : 3.0) / 1000.0; }();
        // Game at 30 (2-field frames): half or more of the last 64 pairs with a gap >= 2 turns it on, 1/8 or fewer turns it off. With
        // the present at up to 60 Hz blending only helps in this case (with the game at 60 it would just add a frame of delay).
        static bool slowGame = false;
        static uint64_t gapBits = 0;   // 1 = pair with a gap >= 2, one bit per new frame
        static uint32_t lastGapG = 0;
        if (S.snap.g != lastGapG && S.prev.valid && S.snap.fields > S.prev.fields)
        {
            lastGapG = S.snap.g;
            gapBits = (gapBits << 1) | (S.snap.fields - S.prev.fields >= 2 ? 1u : 0u);
            int slow = 0;
            for (uint64_t b = gapBits; b; b &= b - 1)
                ++slow;
            if (!slowGame && slow >= 32)
                slowGame = true;
            else if (slowGame && slow <= 8)
                slowGame = false;
        }
        const int presentHz = wotm::settings::g_presentHz.load(std::memory_order_relaxed);
        // A draw that doesn't fit in the present period (wotm_live::g_drawMs, the redraw average): with blending vsync would drop to
        // half, worse than without it. Above 85% of the period it suspends; it comes back below 60%.
        static bool tooSlow = false;
        if (presentHz > 0)
        {
            const double periodMs = 1000.0 / presentHz, ms = wotm_live::g_drawMs;
            const bool was = tooSlow;
            if (!tooSlow && ms > 0.85 * periodMs)
                tooSlow = true;
            else if (tooSlow && ms < 0.6 * periodMs)
                tooSlow = false;
            if (tooSlow != was)
                std::fprintf(stderr, "[interp] redraw of %.2f ms for a period of %.2f ms: blending %s\n", ms, periodMs, tooSlow ? "suspended" : "back on");
        }
        bool suspend = tooSlow;
#ifdef __EMSCRIPTEN__
        // in the browser this thread's redraw time misses the cost (the GPU process runs the WebGL calls later): blending is judged by
        // the present interval it reaches (PaceGuard, wotm_interp.hpp), with a backed-off retry; a hidden tab leaves it as it is
        static wotm::interp::PaceGuard pace;
        static bool paced = false;
        if (presentHz > 0 && !wotmWebHidden())
        {
            const bool was = paced;
            paced = pace.update(wotm_live::hostNow(), presentHz, s_lastBlend);
            if (paced != was)
                std::fprintf(stderr, "[interp] presents every %.2f ms for a period of %.2f ms: blending %s\n", pace.averageMs(), 1000.0 / presentHz,
                             paced ? "suspended" : "tried again");
        }
        suspend = suspend || paced;
#endif
        const bool want = wotm::interp::wanted(wotm::settings::on(wotm::settings::Interp), presentHz, slowGame, suspend, wotm_live::g_localCollect,
                                               wotm::settings::g_netProfile.load(std::memory_order_relaxed));
        wotm_live::g_interpCull.store(want, std::memory_order_relaxed);
        const bool trainOverlay = wotm_training::g_on.load(std::memory_order_relaxed) &&
                                  (wotm_training::g_opts.load(std::memory_order_relaxed) &
                                   (wotm_training::kShowAttacks | wotm_training::kShowHulls | wotm_training::kShowCapsule));
        // blendable pair (x, y): both timestamped, a gap of 1 to 4 fields, no clock gap
        auto pairOk = [](const wotm::Snapshot &x, const wotm::Snapshot &y) {
            const int gap = int(y.fields - x.fields);
            return x.valid && y.valid && x.hostT > 0.0 && y.hostT > 0.0 && gap > 0 && gap <= 4 && y.hostT - x.hostT < 0.1;
        };
        const wotm::Snapshot &A = S.prev, &B = S.snap;
        if (want && !freeView.override && !wotmPaused() && !trainOverlay && S.interpHaveO &&
            !wotm_live::g_speedupActive.load(std::memory_order_acquire) && pairOk(A, B))
        {
            interpOn = true;
            // displayed instant, in fields: one frame (the gap from A to B) behind the game clock, minus the margin
            const int gap = int(B.fields - A.fields);
            const double D = (wotm_live::hostNow() - S.interpO - marginSec) / wotm_live::kFieldSec - double(gap);
            if (fixedAlpha >= 0.f)
                alpha = fixedAlpha;
            else if (D < double(A.fields) && !B.views[0] && !B.views[1] && !B.views[2] && !B.chase && pairOk(S.prev2, A) &&
                     D >= double(S.prev2.fields))
            {
                // B arrived early: the instant is still between P and A
                interpOld = true;
                alpha = float((D - double(S.prev2.fields)) / double(A.fields - S.prev2.fields));
            }
            else
                alpha = float(std::clamp((D - double(A.fields)) / double(gap), 0.0, 1.0));
        }
        static const bool interpLog = std::getenv("WOTM_INTERPLOG") != nullptr;
        if (interpLog && want)
            std::fprintf(stderr, "[interp] t=%.4f g=%u fA=%u fB=%u alpha=%.3f%s%s%s\n", wotm_live::hostNow(), B.g, interpOld ? S.prev2.fields : A.fields,
                         interpOld ? A.fields : B.fields, alpha, interpOn ? "" : " (off)", interpOld ? " (P-A)" : "", fresh ? " new" : "");
    }
    const bool rerender = s_redrawAll || fresh || fadeChanged || freeView.override || !sizeOk || wotm_live::g_localCollect ||
                          (interpOn && alpha - (interpOld ? 2.f : 0.f) != S.lastAlpha) || (nowT - lastFreshT >= 0.04 && nowT - lastRenderT >= 1.0 / 60.0 - 0.001);
    if (rerender)
    {
        S.lastAlpha = interpOn ? alpha - (interpOld ? 2.f : 0.f) : -1.f;   // the (P, A) pair sits below -1
        s_blends += interpOn && alpha < 1.f;
        s_lastBlend = interpOn;
        // input latency: the newest frame this image gives any weight and the newest it shows whole, in frames the present took back
        // from the latest (the pair is A-B, or P-A when B came early)
        const int pairBack = interpOn && interpOld ? 1 : 0;
        wotm::latency::tracker().drew(!interpOn ? 0 : pairBack + (alpha > 0.f ? 0 : 1), !interpOn ? 0 : pairBack + (alpha >= 1.f ? 0 : 1));
    }
    wotm::GameCamera gc = S.snap.cam;
    if (rerender)
    {
        lastRenderT = nowT;
        // redraw time (CPU, until the end of this block), moving average: the interpolation lock (tooSlow) reads it
        struct DrawTimer
        {
            double t0 = wotm_live::hostNow();
            ~DrawTimer()
            {
                // each sample counts for at most two periods: a single isolated redraw (texture load, stage change) doesn't suspend on its own
                const int hz = wotm::settings::g_presentHz.load(std::memory_order_relaxed);
                const double ms = std::min((wotm_live::hostNow() - t0) * 1000.0, hz > 0 ? 2000.0 / hz : 1000.0);
                wotm_live::g_drawMs += (ms - wotm_live::g_drawMs) * 0.05;   // starts at 0: the first redraw (textures) doesn't weigh alone
            }
        } drawTimer;
        ++s_renders;
        const double tDraw0 = GetTime(), cpuDraw0 = wotmThreadCpuMs();   // redraw cost by number of views (PS2X_STATS)
        lastFade = fadeNow;
        lastHasFade = hasFade;
        // Split screen (Snapshot::views): each view is drawn into a half-frame texture, with its own camera, as if it were the
        // whole screen (whatever measures the framebuffer, like flares and the camera aspect ratio, works unchanged), and the two are
        // composited side by side. With 3 and 4 players (320 x 112 views, wotm_split4.inc) the textures are quadrants: view v in column v & 1
        // and row v >> 1; with 3, view 2 is the whole bottom row (640 x 112 viewDef, strip). The free camera (F5) shows only
        // view 0 in fullscreen.
        bool viewOk[4] = {true, false, false, false};
        for (int v = 1; v < 4; ++v)
        {
            const auto &vs = S.snap.views[v - 1];
            viewOk[v] = vs && vs->valid && vs->cam.ok && S.snap.vctx.shared() && !freeView.override;
            nViews += viewOk[v] && wotm_live::localView() < 0;
        }
        // WOTM_LOCALPLAYER=<n> (netcode, each player on their own PC): only player n's view, fullscreen, with its HUD; players 5..8: the
        // chase view (Snapshot::chase); without it, player 1's
        const int localView = wotm_live::localView();
        const bool chaseOk = localView >= 4 && S.snap.chase && S.snap.chase->valid && S.snap.chase->cam.ok;
        const bool ownView = localView > 0 && localView < 4 && viewOk[localView];
        // in the fight's pause the game runs only view 0: behind the menu goes the local view from before the pause
        // (wotm_pauseview.hpp); the free camera shows view 0 and leaves the held one alone
        static wotm::pauseview::Held<wotm::Snapshot> s_pauseHeld;
        wotm::Snapshot *viewOwn = nullptr;
        if (!freeView.override)
            viewOwn = wotm::pauseview::pick(s_pauseHeld, localView > 0 && localView < 4, S.snap.paused,
                                            ownView ? S.snap.views[localView - 1] : std::shared_ptr<wotm::Snapshot>{});
        const wotm::Snapshot *own = chaseOk ? S.snap.chase.get() : viewOwn;
        const wotm::Snapshot *ownPrev = chaseOk ? S.prev.chase.get() : ownView ? S.prev.views[localView - 1].get() : nullptr;
        const bool split = localView < 0 && (viewOk[1] || viewOk[2] || viewOk[3]);
        const bool quad = split && S.snap.vctx.h < 224.f;
        {
            static const bool splitLog = std::getenv("WOTM_SPLITLOG") != nullptr;
            if (splitLog)
                std::fprintf(stderr, "[split] draw g=%u views %d%d%d full=%d -> %d%s\n", S.snap.g, viewOk[1], viewOk[2], viewOk[3],
                             S.snap.vctx.full(), split, quad ? " (quadrants)" : "");
        }
        const bool strip = quad && viewOk[2] && !viewOk[3] && S.snap.views[1]->vctx.w >= 640.f;
        const int VW = RW / 2, VH = quad ? RH / 2 : RH;
        auto viewW = [&](int v) { return strip && v == 2 ? RW : VW; };   // width of view v's texture
        // bars over enemies: in each view's draw, before the HUD (Scene::barPass); drawBar already wants the split-screen cuts
        S.scene.splitEdges = split;
        S.scene.stripView = strip ? 2 : -1;
        S.scene.barsUnderHud = true;
        // MSAA (ANTI-ALIASING option, WOTM_MSAA): drawing into a multisample framebuffer, resolved into the usual texture (wotm_msaa.hpp)
        const int msaaSamples = wotm_live::g_force43 ? 0 : wotm::settings::get(wotm::settings::Msaa);
        wotm::g_beforeDepthRead = wotm::msaa::readDepthIfMsaa;
        wotm::g_depthReadIsMsaa = [] { return wotm::msaa::g_current != nullptr; };
        S.scene.setTexFilter(wotm_live::g_force43 ? 0 : wotm::settings::get(wotm::settings::TexFilter));
        S.scene.hudWide = wotm::settings::on(wotm::settings::HudWide);
        if (msaaSamples <= 1)
            for (wotm::msaa::Target &t : S.vms)
                if (t.on())
                    t.release();
        if (wotm::drawProfOn())
            ++wotm::drawProf().redraws;
        wotm::ProfScope psFrame(wotm::DrawProf::RFrame);
        wotm::GpuTimer::Scope gpuScope;
        // interpolation in split screen: the game's bars and health icon (in view 0's snapshot) and each view's flares go
        // to that view's blended camera (Scene::blendAnchors, blendFlares in showBlend), in a copy made view by view before it's
        // drawn; the icon (whole-window polys) goes back to the Scene after view 0
        static std::vector<wotm::ScreenRect> barsMix;
        static std::vector<wotm::TextQuad> polysMix;
        static wotm::Particles::FlareFrame flaresMix[4];
        const bool splitMix = interpOn && split;
        if (splitMix)
        {
            barsMix = S.snap.screenRects;
            polysMix = S.snap.screenPolys;
        }
        Camera3D popCam[4]{};   // camera of each view (damage numbers on the split screen)
        auto drawView = [&](RenderTexture2D &vrt, const wotm::GameCamera &vc) {
            wotm::ProfScope psView(wotm::DrawProf::RView);
            const int W = viewW(static_cast<int>(&vrt - S.vrts));
            if (vrt.id != 0 && (vrt.texture.width != W || vrt.texture.height != VH))
            {
                UnloadRenderTexture(vrt);
                vrt = RenderTexture2D{};
            }
            if (vrt.id == 0)
            {
                vrt = LoadRenderTexture(W, VH);
                SetTextureFilter(vrt.texture, TEXTURE_FILTER_BILINEAR);
                SetTextureWrap(vrt.texture, TEXTURE_WRAP_CLAMP);
            }
            wotm::msaa::Target &vms = S.vms[&vrt - S.vrts];
            const bool vmsOn = vms.ensure(W, VH, msaaSamples);
            BeginTextureMode(vmsOn ? vms.render() : vrt);
            wotm::msaa::g_current = vmsOn ? &vms : nullptr;
            ClearBackground(BLACK);
            rlSetClipPlanes(0.5, 30000.0);
            Camera3D vc3{};
            vc3.position = {vc.pos[0], vc.pos[1], vc.pos[2]};
            vc3.target = {vc.pos[0] + vc.fwd[0], vc.pos[1] + vc.fwd[1], vc.pos[2] + vc.fwd[2]};
            vc3.up = {vc.up[0], vc.up[1], vc.up[2]};
            vc3.fovy = vc.fovy;
            vc3.projection = CAMERA_PERSPECTIVE;
            popCam[&vrt - S.vrts] = vc3;
            BeginMode3D(vc3);
            wotm_live::g_stage = "draw (view)";
            {
                // this view's bars (they're in view 0's snapshot), at the corner of its texture in the window
                const int v = static_cast<int>(&vrt - S.vrts);
                S.scene.barPass = {splitMix ? &barsMix : &S.snap.screenRects, static_cast<float>(RW), static_cast<float>(RH), v,
                                   static_cast<float>((v & 1) * (RW - VW)), static_cast<float>((v >> 1) * (RH - VH)),
                                   static_cast<float>(W), static_cast<float>(VH)};
            }
            S.scene.draw(ram, false);
            S.scene.barPass = {};
            wotm::endMode3DInTexture();
            BeginMode3D(vc3);   // the view's high-priority list (in rtMain, its hier(v, 1) comes before the text)
            S.scene.drawHp(ram);
            wotm::endMode3DInTexture();
            wotm_live::g_stage = "idle";
            EndTextureMode();
            wotm::msaa::g_current = nullptr;
            if (vmsOn)
                vms.resolve(vrt.id);
        };
        // split screen: each view's flares after all of them are drawn (Scene::deferFlares; the occlusion test waits on the GPU)
        wotm::GameCamera viewCam[4]{};
        S.scene.deferFlares = split;
        ++S.scene.redrawId;
        // each view's depth without waiting on the GPU (the newest ready copy, AsyncDepth; Scene::drawFlaresFor requests this one).
        // In fullscreen, view 0's serves Scene::draw's flare (Scene::fullDepth).
        static wotm::AsyncDepth depth[4];
        static const bool flareSync = std::getenv("WOTM_FLARESYNC") != nullptr;   // the direct read, for comparison
        {
            wotm::ProfScope ps(wotm::DrawProf::RFlares);
            for (int v = 0; v < (split ? 4 : 1); ++v)
                if (viewOk[v])
                    depth[v].fetch(S.scene.redrawId);   // even without a flare: valid tracks the age
        }
        wotm_levelsel::prepare(S.scene, ram);   // our own picture for stages with no art in SHELL (Scene::nodeTexture); outside the menu, none
        for (int v = 1; v < 4; ++v)
            if (split && viewOk[v])
            {
                {
                    wotm::ProfScope ps(wotm::DrawProf::RShow);
                    const auto &va = S.prev.views[v - 1];
                    viewCam[v] = interpOn && va && va->valid ? S.scene.showBlend(*va, *S.snap.views[v - 1], alpha)
                                                             : S.scene.show(*S.snap.views[v - 1]);
                    if (splitMix)
                    {
                        S.scene.blendAnchors(S.snap.anchors, &S.prev.anchors, barsMix, &polysMix);
                        flaresMix[v] = S.scene.fx.flares;
                    }
                }
                drawView(S.vrts[v], viewCam[v]);
            }
        {
            wotm::ProfScope ps(wotm::DrawProf::RShow);
            static long s_cuts = 0;
            bool cut = false;
            gc = !interpOn ? S.scene.show(S.snap) : interpOld ? S.scene.showBlend(S.prev2, S.prev, alpha, &cut) : S.scene.showBlend(S.prev, S.snap, alpha, &cut);
            static const bool interpLog = std::getenv("WOTM_INTERPLOG") != nullptr;
            if (cut && interpLog)
                std::fprintf(stderr, "[interp] camera cut g=%u (%ld)\n", S.snap.g, ++s_cuts);
            if (splitMix)
            {
                if (!interpOld)   // in the (P, A) pair A's anchors don't match B's bars
                {
                    S.scene.blendAnchors(S.snap.anchors, &S.prev.anchors, barsMix, &polysMix);
                    S.scene.screenPolys = polysMix;
                }
                flaresMix[0] = S.scene.fx.flares;
            }
        }
        if (own)   // the local view's scene and camera; bars, fades and HUD quads belong to the frame (they're in view 0's snapshot)
        {
            wotm::ProfScope ps(wotm::DrawProf::RShow);
            std::vector<wotm::ScreenRect> rects = std::move(S.scene.screenRects);
            std::vector<wotm::TextQuad> polys = std::move(S.scene.screenPolys);
            gc = interpOn && !interpOld && ownPrev && ownPrev->valid ? S.scene.showBlend(*ownPrev, *own, alpha) : S.scene.show(*own);
            S.scene.screenRects = std::move(rects);
            S.scene.screenPolys = std::move(polys);
            if (chaseOk)   // the HUD quads belong to the game views; the chase view keeps its own bars (emitChaseHud)
                S.scene.screenPolys.clear();
        }
        // a thin spectator draws every bar its frames carry: the copy's view's, whatever seat it follows (wotm_thin.inc)
        S.scene.localView = (S.snap.vctx.shared() || chaseOk) && !wotmThinActive() ? localView : -1;
        wotm_levelsel::prepare(S.scene, ram);   // with this frame's objects
        viewCam[0] = gc;
        S.snap.cam = gameCam;
        if (freeView.override && freeView.photo)
            wotm_photo::applyToScene(S.scene, ram, gameCam, freeCam, freeView, S.snap.anchors, !S.snap.vctx.full());
        else if (freeView.override)
            wotm_freecam::applyToScene(S.scene, gameCam, freeView.pose);
        if (noHud || hudSetting)
        {
            S.scene.hud.clear();
            S.scene.hp.clear();
            S.scene.hpOverlay.clear();
            S.scene.overlay.clear();
            S.scene.screenPolys.clear();
            auto &rects = S.scene.screenRects;
            rects.erase(std::remove_if(rects.begin(), rects.end(), [](const wotm::ScreenRect &r) { return r.barView >= 0; }), rects.end());
        }
        if (wotm::ScreenRect r{}; wotm_live::shellFadeRect(r))
            S.scene.screenRects.push_back(r);

        S.cur ^= 1;
        for (RenderTexture2D &r : S.rts)
            if (r.id != 0 && (r.texture.width != RW || r.texture.height != RH))   // aspect ratio changed (window resized): rebuild both
            {
                UnloadRenderTexture(r);
                r = RenderTexture2D{};
            }
        for (RenderTexture2D &r : S.rts)
            if (r.id == 0)
            {
                r = LoadRenderTexture(RW, RH);
                SetTextureFilter(r.texture, TEXTURE_FILTER_BILINEAR);
                // texId 0 (previous frame): the video/CLOAK environment map uses REGION_CLAMP on the GS's 640x224 screen, which is the
                // whole texture at 4:3 and the central strip in widescreen (Scene::envUv, gsScreenRect)
                SetTextureWrap(r.texture, TEXTURE_WRAP_CLAMP);
            }
        RenderTexture2D &rt = S.rts[S.cur];

        if (split)
        {
            drawView(S.vrts[0], gc);
            wotm::ProfScope psFl(wotm::DrawProf::RFlares);
            for (int v = 0; v < 4; ++v)
            {
                if (!viewOk[v])
                    continue;
                const wotm::Snapshot &sn = v ? *S.snap.views[v - 1] : S.snap;
                const wotm::GameCamera &vc = viewCam[v];
                // with MSAA the view's depth only exists in the multisample target: the flares go there and the color is resolved again
                const bool vmsOn = S.vms[v].on();
                BeginTextureMode(vmsOn ? S.vms[v].render() : S.vrts[v]);
                wotm::msaa::g_current = vmsOn ? &S.vms[v] : nullptr;
                rlSetClipPlanes(0.5, 30000.0);
                Camera3D vc3{};
                vc3.position = {vc.pos[0], vc.pos[1], vc.pos[2]};
                vc3.target = {vc.pos[0] + vc.fwd[0], vc.pos[1] + vc.fwd[1], vc.pos[2] + vc.fwd[2]};
                vc3.up = {vc.up[0], vc.up[1], vc.up[2]};
                vc3.fovy = vc.fovy;
                vc3.projection = CAMERA_PERSPECTIVE;
                BeginMode3D(vc3);
                S.scene.drawFlaresFor(ram, splitMix ? flaresMix[v] : sn.flares, sn.vctx, flareSync ? nullptr : &depth[v], vmsOn ? S.vms[v].render().id : S.vrts[v].id);
                wotm::endMode3DInTexture();
                EndTextureMode();
                wotm::msaa::g_current = nullptr;
                if (vmsOn)
                    S.vms[v].resolve(S.vrts[v].id);
            }
        }
        S.scene.deferFlares = false;
        // side-choice texture (outside the frame's BeginTextureMode); the font is the previous frame's text atlas
        wotm_padsel::renderUi(S.scene, ram, S.scene.text.empty() ? 0ull : S.scene.text.front().tex0);
        wotm_mainmenu::renderUi(S.scene, ram, S.scene.text.empty() ? 0ull : S.scene.text.front().tex0);
        // panel in the fight's pause: the atlas from the last frame with text (with the panel open the game doesn't write the pause list)
        wotm_mainmenu::renderPauseUi(S.scene, ram, wotm_photo::fontTex0(S.scene.text));
        wotm_optscreen::renderUi();
        if (wotm_legend::g_n)   // native legend in place of the game's (wotm_legend.inc): without its button icons
        {
            S.scene.overlay.clear();
            S.scene.hpOverlay.clear();
        }
        {   // 3D monster on the save list (wotm_savepics.hpp): into its RenderTexture, before the frame; the draw below pastes it in
            static const PS2Runtime::IoPaths &io = PS2Runtime::getIoPaths();
            const wotm::GsScreenRect gr = wotm::gsScreenRect(static_cast<float>(RW), static_cast<float>(RH));
            wotm::savepics::drawer().prepare(io.cdRoot, io.cdImage.string(), gr.w, static_cast<float>(RH));
        }
        const bool msOn = S.ms.ensure(RW, RH, msaaSamples);
        BeginTextureMode(msOn ? S.ms.render() : rt);
        wotm::msaa::g_current = msOn ? &S.ms : nullptr;
        ClearBackground(BLACK);
        rlSetClipPlanes(0.5, 30000.0);
        Camera3D c3{};
        c3.position = {gc.pos[0], gc.pos[1], gc.pos[2]};
        c3.target = {gc.pos[0] + gc.fwd[0], gc.pos[1] + gc.fwd[1], gc.pos[2] + gc.fwd[2]};
        c3.up = {gc.up[0], gc.up[1], gc.up[2]};
        c3.fovy = gc.fovy;
        c3.projection = CAMERA_PERSPECTIVE;
        if (!split)
        {
            wotm_mainmenu::frameCamera(S.scene, ram, c3, static_cast<float>(RW) / static_cast<float>(RH));   // panel open: big screen head-on
            wotm_padsel::frameCamera(S.scene, ram, c3, static_cast<float>(RW) / static_cast<float>(RH));     // 3- and 4-player select: same
        }
        if (split)
        {
            // the halves (or quadrants) copied as they are (GS alpha included, as in the present) and the black strip from
            // Hud::buildSeparator: 6 GS px at view 0's right edge, down to the screen center; with quadrants, also a strip of
            // 3 GS lines between the two rows of views
            rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
            BeginBlendMode(BLEND_CUSTOM);
            for (int v = 0; v < (quad ? 4 : 2); ++v)
                if (viewOk[v])
                    DrawTexturePro(S.vrts[v].texture, Rectangle{0.f, 0.f, static_cast<float>(viewW(v)), -static_cast<float>(VH)},
                                   Rectangle{static_cast<float>((v & 1) * (RW - VW)), static_cast<float>((v >> 1) * (RH - VH)),
                                             static_cast<float>(viewW(v)), static_cast<float>(VH)},
                                   Vector2{0.f, 0.f}, 0.f, WHITE);
            EndBlendMode();
            const wotm::GsScreenRect gr = wotm::gsScreenRect(static_cast<float>(RW), static_cast<float>(RH));
            const float sepW = std::max(1.f, 6.f * gr.w / 640.f);
            DrawRectangleRec(Rectangle{gr.x0 + gr.w * 0.5f - sepW, 0.f, sepW, static_cast<float>(strip ? RH / 2 : RH)}, BLACK);
            if (quad)
            {
                const float sepH = std::max(1.f, 3.f * static_cast<float>(RH) / 224.f);
                DrawRectangleRec(Rectangle{0.f, 0.5f * static_cast<float>(RH) - 0.5f * sepH, static_cast<float>(RW), sepH}, BLACK);
            }
        }
        else
        {
            BeginMode3D(c3);
            wotm_live::g_stage = "draw";
            S.scene.fullDepth = flareSync ? nullptr : &depth[0];
            S.scene.fullDepthFbo = msOn ? S.ms.render().id : rt.id;
            S.scene.barPass = {&S.scene.screenRects, static_cast<float>(RW), static_cast<float>(RH), -1, 0.f, 0.f,
                               static_cast<float>(RW), static_cast<float>(RH)};   // already with the photo mode offset
            S.scene.draw(ram, false);
            S.scene.barPass = {};
            S.scene.fullDepth = nullptr;
            wotm_padsel::drawOnTelao(S.scene, ram, c3);   // 2-player side choice (only in the menu, during the choice)
            wotm_mainmenu::drawOnTelao(S.scene, ram, c3);   // text main menu list
            wotm_gamescreens::frame(S.scene, ram, c3, RW, RH);   // mouse on the game's screens: each item's rectangle
            wotm_optscreen::drawOnBoard(S.scene, ram, c3);   // the game's options screen
            wotm_trainview::draw3d();   // training mode: on top of the scene, no depth test
            wotm_mapedit_view::draw3d();   // map editor: the picked piece, copies and removed pieces
            wotm_live::g_stage = "idle";
            wotm::endMode3DInTexture();
        }
        S.scene.splitEdges = split;
        S.scene.stripView = strip ? 2 : -1;
        if (!wotm_live::liveText(S.scene.text))   // game text (pause menu, HUD): font hooks (wotm::FontText)
            S.scene.updateText(ram);              // replay: GS sprites read from the snapshot's fontPacket
        const uint64_t fontTex0 = wotm_photo::fontTex0(S.scene.text);   // the legend writes with it even with no text in the frame
        if (photoHide)
            S.scene.text.clear();   // photo mode with the HUD hidden
        S.scene.drawQuads(S.scene.screenPolys, static_cast<float>(RW), static_cast<float>(RH));   // ScreenPolys HUD (health icon)
        S.scene.drawScreenRects(static_cast<float>(RW), static_cast<float>(RH), true);   // fades dispatched before the text
        if (!split)
        {
            BeginMode3D(c3);   // high-priority list: after those fades (ShellRtLoop::endField), before the text
            S.scene.drawHp(ram);
            wotm::endMode3DInTexture();
        }
        {
            // Monster logo and stage picture on the save list (wotm_savepics.hpp): over the frame, under the text
            static const PS2Runtime::IoPaths &io = PS2Runtime::getIoPaths();
            const wotm::GsScreenRect gr = wotm::gsScreenRect(static_cast<float>(RW), static_cast<float>(RH));
            wotm::savepics::drawer().draw(io.cdRoot, io.cdImage.string(), gr.x0, gr.w, static_cast<float>(RH));
        }
        wotm_pausemenu::drawBox2d(RW, RH, !S.scene.text.empty());   // pause list box (under its text)
        S.scene.drawQuads(S.scene.text, static_cast<float>(RW), static_cast<float>(RH));
        wotm_levelsel::drawBadge(S.scene.text, ram, RW, RH);   // UNUSED badge next to the names of stages the retail game doesn't offer
        wotm_mainmenu::drawPausePanel2d(RW, RH);   // "recompiled options" panel in the fight's pause (wotm_pausemenu.inc)
        wotm_padsel::drawBar2d(RW, RH);            // monster bar for the native select screen (above the bottom black strip)
        {
            // Save list (wotm_save.inc, on the EE thread): the name of the confirm button on the current device
            // (wotmPublishConfirmLabel, wotm_live.inc), and the bottom legend when loading (in the menu; when saving, in a stage, the
            // black strip would cover the fight)
            namespace st = wotm::settings;
            using wotm_legend::bind;
            const wotm_legend::Icon ok = wotmPublishConfirmLabel();
            if (wotm::mouse::saveListMode() == 1)
                wotm_legend::post({{bind(st::BUp), bind(st::BDown), "SELECT"}, {ok, {}, "LOAD"}, {bind(st::BTriangle), {}, "BACK"}}, 1.f);
        }
        wotm_legend::draw(S.scene, ram, fontTex0, RW, RH);   // legend and hint for the native menus and photo mode
        S.scene.drawScreenRects(static_cast<float>(RW), static_cast<float>(RH));   // the remaining fades, on top of everything
        if (!photoHide && !split)   // damage numbers (WOTM_DAMAGEPOP mod; empty without it)
            drawDamagePopups(S.scene, c3, RW, RH, Rectangle{0.f, 0.f, static_cast<float>(RW), static_cast<float>(RH)});
        else if (!photoHide)
            for (int v = 0; v < (quad ? 4 : 2); ++v)
                if (viewOk[v])
                    drawDamagePopups(S.scene, popCam[v], RW, RH,
                                     Rectangle{static_cast<float>((v & 1) * (RW - VW)), static_cast<float>((v >> 1) * (RH - VH)),
                                               static_cast<float>(viewW(v)), static_cast<float>(VH)});
        // the Mecha's turret camera reticle (wotm_mechacam.inc): the screen's center is where the laser goes. Only the view on screen (the one
        // view drawn full screen: this PC's seat when its own view is up, else view 0; none for the chase view), and kept under HIDE HUD (only
        // photo mode's own hide takes it away)
        if (const int rv = localView >= 4 ? -1 : ownView ? localView : 0; !split && rv >= 0 && !(freeView.override && freeView.photo && freeView.hideHud))
            if (const float rw = g_wotmMechaReticle[rv].load(std::memory_order_relaxed); rw > 0.f)
            {
                const float cx = RW * 0.5f, cy = RH * 0.5f, r = RH * 0.022f, g = r * 0.45f, t = std::max(2.f, RH / 540.f);
                const Color col = {255, 90, 40, static_cast<unsigned char>(220.f * rw)}, dark = {0, 0, 0, static_cast<unsigned char>(140.f * rw)};
                for (int pass = 0; pass < 2; ++pass)
                {
                    const Color c = pass ? col : dark;
                    const float th = pass ? t : t + 2.f;
                    DrawRing({cx, cy}, r - th * 0.5f, r + th * 0.5f, 0.f, 360.f, 48, c);
                    DrawLineEx({cx - r - g * 2.f, cy}, {cx - r + g, cy}, th, c);
                    DrawLineEx({cx + r - g, cy}, {cx + r + g * 2.f, cy}, th, c);
                    DrawLineEx({cx, cy - r - g * 2.f}, {cx, cy - r + g}, th, c);
                    DrawLineEx({cx, cy + r - g}, {cx, cy + r + g * 2.f}, th, c);
                }
                DrawCircleV({cx, cy}, t, col);
            }
        if (!photoHide)
            wotm_trainview::drawPanel(S.scene, ram, fontTex0, RW, RH);   // training mode: damage panel (empty when off)
        EndTextureMode();
        wotm::msaa::g_current = nullptr;
        if (msOn)
            S.ms.resolve(rt.id);
        wotm_photo::afterRender();   // photo mode: saves the requested frame (it came out without the legend)
        s_drawMs[nViews] += (GetTime() - tDraw0) * 1000.0;
        s_drawCpu[nViews] += wotmThreadCpuMs() - cpuDraw0;   // 15.6 ms steps on Windows: only meaningful as an average
        ++s_drawN[nViews];

        {   // WOTM_SHOTS=<s>[,<s>...]: saves the native frame to shot_<s>.png (current folder) when the window clock passes each <s>
            // seconds; for checking screens live with a scripted pad (PS2X_PAD), without a key
            static std::vector<double> shots = [] {
                std::vector<double> v;
                if (const char *s = std::getenv("WOTM_SHOTS"))
                    for (const char *p = s; *p;) {
                        char *e = nullptr;
                        const double t = std::strtod(p, &e);
                        if (e == p) break;
                        v.push_back(t);
                        p = (*e == ',') ? e + 1 : e;
                    }
                return v;
            }();
            static size_t next = 0;
            if (next < shots.size() && GetTime() >= shots[next]) {
                char name[64];
                std::snprintf(name, sizeof name, "shot_%g.png", shots[next]);
                if (wotm_live::exportFrame(name)) std::fprintf(stderr, "[shot] %s (g_frame %u)\n", name, ram.u32(0x006F7E38));
                ++next;
            }
        }
        {   // WOTM_FRAMESHOTS=<g_frame>[,...]: the native frame of those fight frames (wotm_frameshots.hpp, frameShot), so two builds of the
            // same deterministic fight (WOTM_FIXEDSTEP, WOTM_INTERP=0) can be compared pixel for pixel
            static wotm::FrameShots frameShots(std::getenv("WOTM_FRAMESHOTS"));
            if (frameShots.any()) {
                const uint32_t live = ram.u32(wotm::sym::g_frame);
                const uint32_t frame = wotm::FrameShots::shownFrame(S.snap.valid, S.snap.g, live);
                const uint32_t want = frameShots.take(frame);
                if (want != wotm::FrameShots::kNone)
                {   // the drawn view's camera too (WOTM_LOCALPLAYER's: a chase seat's or a split view's), so two runs' pictures can be
                    // checked for the same view
                    const int lv = wotm_live::localView();
                    const wotm::Snapshot *v = lv >= 4 ? S.snap.chase.get() : lv > 0 && lv < 4 ? S.snap.views[lv - 1].get() : nullptr;
                    const wotm::GameCamera &c = v && v->valid ? v->cam : S.snap.cam;
                    std::fprintf(stderr, "[frameshot] %u at drawn frame %u (live g_frame %u), camera %.9g %.9g %.9g fwd %.9g %.9g %.9g: %s\n",
                                 want, frame, live, c.pos[0], c.pos[1], c.pos[2], c.fwd[0], c.fwd[1], c.fwd[2],
                                 wotm_live::frameShot(want, frame) ? "taken" : "failed");
                }
            }
        }
    }

    // frame in the window, keeping the aspect ratio (bars only if the window leaves 4:3..32:9 or with a fixed WOTM_ASPECT)
    const float sw = static_cast<float>(GetScreenWidth()), sh = static_cast<float>(GetScreenHeight());
    const float k = std::min(sw / RW, sh / RH);
    const Rectangle src{0.f, 0.f, static_cast<float>(RW), -static_cast<float>(RH)};
    const Rectangle dst{(sw - RW * k) * 0.5f, (sh - RH * k) * 0.5f, RW * k, RH * k};
    wotm_pad::pointerFrame(dst, RW, RH);   // mouse in menus: position in the native frame, clicks and wheel (wotm_mouse.hpp)
    {   // and in PS2 screen units (game text), for the EE thread
        const wotm::mouse::Pointer &p = wotm::mouse::g_ptr;
        const wotm::GsScreenRect gr = wotm::gsScreenRect(static_cast<float>(RW), static_cast<float>(RH));
        wotm::mouse::publishGs(p.in, (p.x - gr.x0) * 640.f / gr.w, p.y * 224.f / static_cast<float>(RH));
    }
    // No blending: the frame's alpha is whatever the GS blends left (normal ones lower it, additive raises it to 1.0), not opacity. With
    // BLEND_ALPHA over black the scene came out darkened by the alpha, and the additive quads (power-up halo) became bright rectangles.
    rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM);
    DrawTexturePro(S.rts[S.cur].texture, src, dst, Vector2{0.f, 0.f}, 0.f, WHITE);
    EndBlendMode();

    {   // FPS counter (off at startup; F3 toggles): "game" = game frames per second (g_frame, 0x6F7E38); "screen" = native draws per second
        static bool show = false;
        static uint32_t lastG = 0;
        static double lastT = 0.0;
        static int drawn = 0;
        static float gameFps = 0.f, screenFps = 0.f;
        if (IsKeyPressed(KEY_F3))
            show = !show;
        ++drawn;
        const double now = GetTime();
        static const bool camLog = std::getenv("WOTM_CAMLOG") != nullptr;   // diagnostics: time series of the camera read (one [cam] per draw)
        if (camLog)
        {
            // _cs of views 0 and 1 (pointers) and the forward of worldToScreenMat (row 3), read now: tells a camera switch apart from a torn read
            const uint32_t wm = wotm::addr::worldToScreenMat;
            const uint32_t cs = ram.u32(wotm::addr::viewInfo);
            float csp[3] = {0, 0, 0}, csu[3] = {0, 0, 0};
            if (ram.ok(cs, 0x60))
                for (int i = 0; i < 3; ++i) { csp[i] = ram.f32(cs + 0x10 + 4 * i); csu[i] = ram.f32(cs + 0x40 + 4 * i); }
            std::fprintf(stderr, "[cam] t=%.4f g=%u fov=%.2f pos=%.2f,%.2f,%.2f fwd=%.4f,%.4f,%.4f cs=%x,%x wm3=%.4f,%.4f,%.4f csp=%.2f,%.2f,%.2f "
                                 "up=%.4f,%.4f,%.4f csu=%.4f,%.4f,%.4f\n",
                         now, ram.u32(wotm::sym::g_frame), gc.fovy, gc.pos[0], gc.pos[1], gc.pos[2], gc.fwd[0], gc.fwd[1], gc.fwd[2], cs,
                         ram.u32(wotm::addr::viewInfo + 0x14), ram.f32(wm + 0x30), ram.f32(wm + 0x34), ram.f32(wm + 0x38), csp[0], csp[1], csp[2],
                         gc.up[0], gc.up[1], gc.up[2], csu[0], csu[1], csu[2]);
        }
        if (lastT == 0.0)
        {
            lastT = now;
            lastG = ram.u32(wotm::sym::g_frame);
        }
        else if (now - lastT >= 0.5)
        {
            const uint32_t g = ram.u32(wotm::sym::g_frame);
            gameFps = static_cast<float>(g - lastG) / static_cast<float>(now - lastT);
            screenFps = static_cast<float>(drawn) / static_cast<float>(now - lastT);
            lastG = g;
            drawn = 0;
            lastT = now;
        }
        if (show && !wotm_live::g_hideFps)
        {
            char line[128];
            std::snprintf(line, sizeof line, "game %.1f fps | screen %.1f fps", gameFps, screenFps);
            const int fs = overlayPx(20), at = overlayPx(10);
            DrawText(line, at + 1, at + 1, fs, BLACK);
            DrawText(line, at, at, fs, gameFps >= 55.f ? GREEN : (gameFps >= 30.f ? YELLOW : RED));
        }
    }

    {   // debug menu: its keys and the cheats they set are wotmDebugMenuKeys' (wotm_live.inc); drawn here
        const WotmDebugMenu menu = wotmDebugMenuKeys();
        const bool open = menu.open;
        const int killWho = menu.killWho;
        const uint32_t c = menu.cheats;
        const uint32_t s2 = (c & kCheatStaminaMask) / kCheatStamina1;
        static const char *const stName[3] = {"normal", "full", "rage (130)"};
        const int fs = overlayPx(20), x = overlayPx(10), top = overlayPx(40);
        if (open)
        {
            char lines[12][64];
            int nl = 0;
            std::snprintf(lines[nl++], 64, "DEBUG (F1 closes)");
            std::snprintf(lines[nl++], 64, "1  Invincible        %s", (c & kCheatInvincible) ? "ON" : "-");
            std::snprintf(lines[nl++], 64, "2  Stamina           %s", stName[s2]);
            std::snprintf(lines[nl++], 64, "3  Special ready     %s", (c & kCheatSpecial) ? "ON" : "-");
            std::snprintf(lines[nl++], 64, "4  Cloak (invisible) %s", (c & kCheatCloak) ? "ON" : "-");
            std::snprintf(lines[nl++], 64, "5  Game's god mode   %s", (c & kCheatGod) ? "ON" : "-");
            std::snprintf(lines[nl++], 64, "6  Win the fight (knocks out the AIs)");
            static const char *const whoName[5] = {"all players", "P1", "P2", "P3", "P4"};
            std::snprintf(lines[nl++], 64, "7  Kill target       %s", whoName[killWho]);
            std::snprintf(lines[nl++], 64, "8  Kill (loses a life)");
            int w = 0;
            for (int i = 0; i < nl; ++i)
                w = std::max(w, MeasureText(lines[i], fs));
            DrawRectangle(x - 6, top - 6, w + 12, nl * (fs + 4) + 8, Color{0, 0, 0, 170});
            for (int i = 0; i < nl; ++i)
                DrawText(lines[i], x, top + i * (fs + 4), fs, i == 0 ? YELLOW : RAYWHITE);
        }
        else if (c)
        {   // closed: short reminder of what's on
            char line[96];
            std::snprintf(line, sizeof line, "debug:%s%s%s%s%s", (c & kCheatInvincible) ? " INV" : "", s2 == 1 ? " STA" : (s2 == 2 ? " RAGE" : ""),
                          (c & kCheatSpecial) ? " SPC" : "", (c & kCheatCloak) ? " CLOAK" : "", (c & kCheatGod) ? " GOD" : "");
            DrawText(line, x + 1, top + 1, fs, BLACK);
            DrawText(line, x, top, fs, ORANGE);
        }
    }


    wotm_mapedit_view::draw2d();   // map editor: crosshair and panel

    if (wotm_netstatus::g_active)
    {   // network match: ping and delay in the corner; when waiting for someone or stopped, the message in the center
        const int fs = overlayPx(18), sw = GetScreenWidth(), sh = GetScreenHeight();
        char line[160];
        if (wotm_netstatus::g_watching)
        {
            // a spectator: whose view it follows and how far behind the fight it runs, and the keys (watchKeys): 1 to 8 a seat (Shift: 9 to
            // 16), 0 every view
            wotm_live::watchKeys();
            const int v = wotm_live::localSeat();
            const uint32_t lag = wotm_netstatus::g_lag.load();
            const std::string who = v < 0 ? "every view" : wotm_netstatus::nameOf(v) + " (" + std::to_string(v + 1) + ")";
            const bool past8 = [] { std::lock_guard<std::mutex> lk(wotm_netstatus::g_mx); return wotm_netstatus::g_names.size() > 8u; }();
            std::snprintf(line, sizeof line, "Watching %s | %s, 0 all | %s", who.c_str(), past8 ? "1-8 seat, Shift 9-16" : "1-8 seat",
                          lag < 5u ? "live" : (std::to_string(lag) + " frames behind").c_str());
        }
        else
            std::snprintf(line, sizeof line, "ping %u ms | delay %u", wotm_netstatus::g_pingMs.load(), wotm_netstatus::g_delay.load());
        const int lw = MeasureText(line, fs);
        const int at = overlayPx(10);
        DrawText(line, sw - lw - at + 1, at + 1, fs, BLACK);
        DrawText(line, sw - lw - at, at, fs, LIGHTGRAY);
        const std::string msg = wotm_netstatus::message();
        if (!msg.empty())
        {
            const int mfs = overlayPx(28), mw = MeasureText(msg.c_str(), mfs), pad = overlayPx(16);
            DrawRectangle((sw - mw) / 2 - pad, sh / 2 - mfs, mw + 2 * pad, mfs * 2, Color{0, 0, 0, 190});
            DrawText(msg.c_str(), (sw - mw) / 2, sh / 2 - mfs / 2, mfs, YELLOW);
        }
    }
    if (wotmThinActive())   // a thin player's presses, at once (wotm_thin.inc), over the bottom of the game's frame
        wotm_thin::drawEcho(dst, overlayPx(12));

    if (++S.frame % 300 == 0 && std::getenv("PS2X_STATS"))
        std::fprintf(stderr, "[native] frame %ld redraws=%ld blended=%ld t=%.1f items=%zu sky=%zu rtx=%s\n", S.frame, s_renders, s_blends, GetTime(),
                     S.scene.items.size(), S.scene.sky.size(), S.rtxPath.c_str());
    if (S.frame % 300 == 0 && std::getenv("PS2X_STATS"))
    {
        std::fprintf(stderr, "[native] redraw:");
        for (int n = 1; n <= 4; ++n)
            if (s_drawN[n])
                std::fprintf(stderr, " %d view%s %.2f ms (CPU %.2f) x %ld;", n, n > 1 ? "s" : "", s_drawMs[n] / s_drawN[n], s_drawCpu[n] / s_drawN[n], s_drawN[n]);
        std::fprintf(stderr, "\n");
        for (int n = 0; n < 5; ++n)
        {
            s_drawMs[n] = s_drawCpu[n] = 0.0;
            s_drawN[n] = 0;
        }
        if (wotm::drawProfOn())   // WOTM_DRAWSTATS: per-drawn-view average of each Scene::draw phase
        {
            wotm::DrawProf &p = wotm::drawProf();
            const double k = p.views ? 1.0 / double(p.views) : 0.0;
            std::fprintf(stderr, "[native] draw per view (x %ld): sky %.2f traversal %.2f OT %.2f shadows %.2f (silhouettes %.2f) sprites %.2f "
                         "particles %.2f HUD %.2f ms (batch flushes %.2f, vertices on threads %.2f); %.0f batches (%.0f draws), %.0f vertices (%.0f emitted, %.0f from the arena, %.0f uploaded to it); silhouettes %ld rebuilt, %ld reused\n", p.views, p.ms[wotm::DrawProf::Sky] * k, p.ms[wotm::DrawProf::Trav] * k,
                         p.ms[wotm::DrawProf::AlphaOT] * k, p.ms[wotm::DrawProf::Shadows] * k, p.ms[wotm::DrawProf::ShadowTex] * k,
                         p.ms[wotm::DrawProf::Sprites] * k, p.ms[wotm::DrawProf::Fx] * k, p.ms[wotm::DrawProf::Hud] * k, p.ms[wotm::DrawProf::Flush] * k, p.ms[wotm::DrawProf::Jobs] * k,
                         double(p.batches) * k, double(p.draws) * k,
                         double(p.verts) * k, double(p.emitted) * k, double(p.resident) * k, double(p.resUp) * k, p.shadowMiss, p.shadowHit);
            const double r = p.redraws ? 1.0 / double(p.redraws) : 0.0;
            {
                wotm::GpuTimer &g = wotm::GpuTimer::get();
                std::fprintf(stderr, "[native] GPU per redraw: %.2f ms (x %ld)\n", g.n ? g.ms / double(g.n) : 0.0, g.n);
                g.ms = 0.0;
                g.n = 0;
                std::fprintf(stderr, "[native] VtxStream per redraw: upload %.2f ms (%.2f MB), draws and states %.2f ms\n", wotm::VtxStream::upMs * r,
                             wotm::VtxStream::upBytes * r / 1048576.0, wotm::VtxStream::drawMs * r);
                wotm::VtxStream::upMs = wotm::VtxStream::drawMs = wotm::VtxStream::upBytes = 0.0;
            }
            std::fprintf(stderr, "[native] per redraw (x %ld): total %.2f, show %.2f, views %.2f, deferred flares %.2f, rest %.2f ms\n", p.redraws,
                         p.ms[wotm::DrawProf::RFrame] * r, p.ms[wotm::DrawProf::RShow] * r, p.ms[wotm::DrawProf::RView] * r,
                         p.ms[wotm::DrawProf::RFlares] * r,
                         (p.ms[wotm::DrawProf::RFrame] - p.ms[wotm::DrawProf::RShow] - p.ms[wotm::DrawProf::RView] - p.ms[wotm::DrawProf::RFlares]) * r);
            p = wotm::DrawProf{};
        }
    }
    return true;
}
// Called on the game thread right after particleDraw (hook_particleDraw, main.cpp): copies the already projected lens flare list
// (Particles::captureFlares); the present arrives too late (the next frame's hier has already rebuilt it).
void wotmFlareCapture(const uint8_t *rdram)
{
    if (rdram)
        wotm::Particles::captureFlares(wotm::Ram{rdram, PS2_RAM_SIZE});
}
