// ABOUTME: The window and the present setup: crash report, the present's state, frame size and aspect, present rate,
// ABOUTME: monitor and fullscreen; included by wotm_live.inc (presentation: changing it keeps the simulation id).
unsigned wotmLevelPatchLoads();   // wotm_levelpatch.inc: bumps on every applied level patch (F10 reload mesh cache bust)

namespace wotm_live
{
inline const char *g_stage = "idle";   // native layer step in progress (to locate the crash)
#ifdef _WIN32
// Crash diagnostics: without windows.h (it conflicts with raylib), mirrors only what the filter needs.
struct ExcRecord
{
    unsigned long code, flags;
    ExcRecord *next;
    void *address;
    unsigned long nparams;
    unsigned long long info[15];
};
struct ExcPointers
{
    ExcRecord *rec;
    void *ctx;
};
extern "C" __declspec(dllimport) void *__stdcall SetUnhandledExceptionFilter(long(__stdcall *)(ExcPointers *));
extern "C" __declspec(dllimport) void *__stdcall GetModuleHandleA(const char *);
inline long __stdcall crashFilter(ExcPointers *e)
{
    const char *base = static_cast<const char *>(GetModuleHandleA(nullptr));
    std::fprintf(stderr, "[CRASH] code=0x%08lx addr=%p (exe+0x%llx) stage=%s", e->rec->code, e->rec->address,
                 (unsigned long long)(static_cast<const char *>(e->rec->address) - base), g_stage);
    if (e->rec->code == 0xC0000005)
        std::fprintf(stderr, " access=%s address=0x%llx", e->rec->info[0] == 1 ? "write" : (e->rec->info[0] == 8 ? "execute" : "read"), e->rec->info[1]);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    return 0; // EXCEPTION_CONTINUE_SEARCH
}
#else
// Crash diagnostics outside Windows: the same [CRASH] line as crashFilter, from a signal handler, then the stack (wotmCrashTrace) and
// the signal's default action (the process ends with it; core dump if enabled). fprintf isn't async-signal-safe: like the Windows
// filter this runs once, in a process that is already dying, where a best-effort report is worth it. The alternate stack is only the
// installing thread's (the window's): a stack overflow on another thread ends without the report.
inline void crashSignal(int sig, siginfo_t *info, void *uctx)
{
    std::fprintf(stderr, "[CRASH] signal=%d (%s) addr=%p stage=%s\n", sig, strsignal(sig), info ? info->si_addr : nullptr, g_stage);
    std::fflush(stderr);
    static bool traced = false;   // only the first crash: the stack of a second one (inside the trace) doesn't help
    if (!traced)
    {
        traced = true;
        wotmCrashTrace(uctx);
    }
    raise(sig);   // SA_RESETHAND put the default action back
}
inline void installCrashHandler()
{
    static char altStack[1 << 16];
    stack_t ss{};
    ss.ss_sp = altStack;
    ss.ss_size = sizeof altStack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = crashSignal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        sigaction(sig, &sa, nullptr);
}
#endif // _WIN32
struct State
{
    wotm::Scene scene;
    RenderTexture2D rts[2]{};   // alternating: the previous frame's and the texture for texId 0 (the game samples the displayed buffer)
    RenderTexture2D vrts[4]{};  // split screen: one per view (half or quadrant of the frame), composited into rts[cur]
    wotm::msaa::Target ms, vms[4];   // with MSAA: where the frame and the views are drawn before being resolved into rts/vrts
    int cur = 0;
    uint32_t levelSig = 0;
    bool rtxChosen = false;
    std::string rtxPath;
    long frame = 0;
    wotm::Snapshot snap;   // the game's latest frame (drawn until the next one)
    // Frame interpolation (wotmDrawNative): the frame before snap (A; snap is B), the one before that (P, without the particle
    // copy: only the matrices and camera, for the instant before A when B arrives early) and the display clock
    wotm::Snapshot prev, prev2;
    double interpO = 0.0;      // host clock (s) at which the game would be at field 0, filtered (interpTarget)
    bool interpHaveO = false;
    float lastAlpha = -1.f;    // alpha of the last redraw (-1: no blending)
};

// Loaded stage: only the header of the level image (NGP file 0: 0xA00000, or a super map's above the 64 MB layout; N and the N
// root-node pointers, docs/FORMATOS.md) and the texture
// address. The nodes right after it are live state (the menu rewrites matrices there every frame during screen transitions, which
// invalidated the whole scene each frame: screens at ~16/s).
inline uint32_t levelSignature(const wotm::Ram &ram)
{
    uint32_t h = ram.u32(wotm::addr::tempVramTexAddr) * 2654435761u;
    const uint32_t img = wotm::FileView<wotm::Ram>(ram).addr(1, 0);
    const uint32_t n = std::min<uint32_t>(ram.u32(img), 255u);
    for (uint32_t k = 0; k <= n; ++k)
        h = (h ^ ram.u32(img + 4 * k)) * 16777619u;
    return (h ^ ::wotmLevelPatchLoads()) * 16777619u;
}

} // namespace wotm_live

// Draws the stage read from RAM (no VU1/GS) over the frame; returns false (and draws nothing) when no stage is loaded.
namespace wotm_live
{
static bool g_hideFps = false;   // replay (--vu1cmp, wotm_vu1check.inc): native image without the FPS counter
static bool g_force43 = false;   // replay: 4:3 frame, like the GS reference image
static bool g_localCollect = false;   // replay (--vu1cmp): with no game running, the present reads the snapshot's RAM itself
// WOTM_LOCALPLAYER=<n> (1..16): the local player's view, the game slot of seat n - 1 (0..3 a game player's view, 4..15 a pad seat's
// native chase camera, Snapshot::chase; wotm::seats::slotOfSeat); -1 without it (all views, as the game composes them). A spectator
// switches the seat with the keys (watchKeys, wotm_live.inc); localSeat is the seat itself
static int localView() { return wotm_netstatus::localSlot(); }
static int localSeat() { return wotm_netstatus::g_localView.load(std::memory_order_relaxed); }

// Widescreen (Hor+): the vertical FOV is the game's and the width follows the aspect ratio. The Aspect option (WOTM_ASPECT=W:H,
// wotm_settings.hpp, live) fixes the ratio (4:3 = the original screen, with side bars); when dynamic, the ratio follows the window
// (between 4:3 and 32:9), which opens at 16:9.
static float fixedAspect() { return wotm::settings::aspectRatio(); }
static float viewAspect()
{
    if (g_force43)
        return 4.f / 3.f;
    if (const float a = fixedAspect())
        return a;
    const float sh = static_cast<float>(GetScreenHeight());
    return sh > 0.f ? std::clamp(static_cast<float>(GetScreenWidth()) / sh, 4.f / 3.f, 32.f / 9.f) : 4.f / 3.f;
}
// Native frame height in pixels (Res option, WOTM_RES=<lines>, default 720, live; the PS2 screen has 448, 224 per field; 0 = the
// height of the window or fullscreen, in pixels) times the scale (RenderScale option, WOTM_RENDERSCALE=<%>: above 100 is supersampling,
// and the present scales down with a bilinear filter); the width comes from the aspect ratio, capped at 16384. When it changes, drawing
// rebuilds the frame textures (wotmDrawNative, sizeOk). Replay (--vu1cmp) stays at 720, like the comparisons already recorded.
static int baseHeight()
{
    const int res = wotm::settings::get(wotm::settings::Res);
    if (res > 0)
        return res;
    const int h = GetRenderHeight();
    static int logged = -1;
    if (h != logged)
    {
        logged = h;
        std::fprintf(stderr, "[native] frame from the window: %d lines (window %dx%d, framebuffer %dx%d)\n", h, GetScreenWidth(), GetScreenHeight(),
                     GetRenderWidth(), h);
    }
    return h > 0 ? h : 720;
}
static float viewAspect();
static int renderHeight()
{
    if (g_force43)
        return 720;
    const int scale = std::clamp(wotm::settings::get(wotm::settings::RenderScale), 25, 400);
    const int h = static_cast<int>(std::lround(baseHeight() * (scale / 100.0)));
    return std::clamp(h, 112, std::min(8640, static_cast<int>(16384.f / viewAspect())));
}
// Once, on the first present (wotmDrawScene, before the intro): WOTM_FULLSCREEN=1|2 goes to borderless or exclusive fullscreen (monitor
// aspect ratio; with a fixed WOTM_ASPECT the frame gets bars); otherwise the runtime's 960x720 window becomes the native frame size
// (renderHeight at the aspect ratio), shrunk to fit the monitor. The frame doesn't depend on the window: only the final upscale changes.
// Present rate: WOTM_HZ=<n> (default: the window's monitor rate) with the monitor's vsync (WOTM_VSYNC=0 turns it off and limits by the
// clock only). Game logic stays at 60: the present only redraws the scene when a new frame arrives (wotmDrawNative, "redraw") and
// otherwise re-presents the last image. The gain: steady pacing (no beat between raylib's 60 and the monitor), no tearing.
// The runtime opened with a fixed SetTargetFPS(60) (ps2_runtime.cpp); here it is replaced on the first present.
// Rate and Vsync options (wotm_settings.hpp), live: applyVideoSettings calls this again when they change.
static void initPresentRate()
{
#ifdef __EMSCRIPTEN__
    // The browser presents on every animation frame (wotmWebPresent), at the display's rate, which the page measures before the game
    // starts (WOTM_DISPLAY_HZ, web/display.js): raylib can't query it. The Rate option only lowers the rate the drawing assumes (60
    // turns frame interpolation off); Vsync has no effect.
    static const int monHz = [] { const char *e = std::getenv("WOTM_DISPLAY_HZ"); return e ? std::max(0, std::atoi(e)) : 0; }();
#else
    const int mon = GetCurrentMonitor(), monHz = GetMonitorRefreshRate(mon);
#endif
    int hz = wotm::settings::get(wotm::settings::Rate);
    if (hz <= 0)
        hz = monHz > 0 ? monHz : 60;
    hz = std::clamp(hz, 30, 1000);
#ifdef __EMSCRIPTEN__
    const int webHz = std::min(hz, monHz > 0 ? monHz : 60);   // an unmeasured display is taken as 60
    wotm::settings::g_presentHz.store(webHz, std::memory_order_relaxed);
    std::fprintf(stderr, "[native] present: %d Hz (display %d Hz, WOTM_HZ)\n", webHz, monHz);
    return;
#endif
    const bool vsync = wotm::settings::on(wotm::settings::Vsync);
    if (vsync)
        SetWindowState(FLAG_VSYNC_HINT);
    else
        ClearWindowState(FLAG_VSYNC_HINT);
    // with vsync at the monitor rate the buffer swap does the pacing; below it the time limit divides (60 out of 180 = 1 in 3)
    SetTargetFPS(vsync && hz >= monHz ? 0 : hz);
    const int eff = vsync && monHz > 0 ? std::min(hz, monHz) : hz;
    wotm::settings::g_presentHz.store(eff, std::memory_order_relaxed);
    std::fprintf(stderr, "[native] present: %d Hz (monitor %d Hz), vsync %s (WOTM_HZ, WOTM_VSYNC)\n", eff, monHz, vsync ? "on" : "off");
}

#ifdef __EMSCRIPTEN__
// The browser version fills the page, in device pixels, so a high-density screen gets its full sharpness (the present letterboxes the
// game's frame either way). raylib sizes the canvas in CSS pixels, at start and on every page resize, so each present puts it back.
static void fitCanvas()
{
    int pw = 0, ph = 0;
    wotmWebPageSize(pw, ph);
    if (pw <= 0 || ph <= 0 || (pw == GetScreenWidth() && ph == GetScreenHeight()))
        return;
    SetWindowSize(pw, ph);
    std::fprintf(stderr, "[native] canvas %dx%d (the page, in device pixels)\n", pw, ph);
}
#endif

// Window: the largest one at the fixed aspect ratio (or 16:9) inside 90% of the monitor, centered (wotm_windowfit.hpp, #6). The render
// resolution (Res) is its own setting, scaled on present, so it never resizes the window. WOTM_WINDOW=<lines> caps the height (checks).
static void fitWindow()
{
#ifdef __EMSCRIPTEN__
    fitCanvas();
    return;
#endif
    const float a = fixedAspect() ? fixedAspect() : 16.f / 9.f;
    static const int cap = [] { const char *e = std::getenv("WOTM_WINDOW"); return e ? std::max(0, std::atoi(e)) : 0; }();
    const int mon = GetCurrentMonitor(), mw = GetMonitorWidth(mon), mh = GetMonitorHeight(mon);
    int w = 0, h = 0;
    wotm::windowfit::size(a, mw, mh, w, h, cap);
    SetWindowSize(w, h);
    std::fprintf(stderr, "[native] window %dx%d (monitor %dx%d, WOTM_WINDOW to cap the height)\n", w, h, mw, mh);
    if (mw > 0 && mh > 0)
    {
        const Vector2 p = GetMonitorPosition(mon);
        SetWindowPosition(static_cast<int>(p.x) + (mw - w) / 2, static_cast<int>(p.y) + (mh - h) / 2);
    }
}

// Fullscreen kind (Display option, WOTM_FULLSCREEN): 1 = borderless (a monitor-sized window, the desktop doesn't change mode), 2 =
// exclusive (the monitor switches to the window's mode, at its native resolution). F11 toggles between the window and the chosen kind
// (with the option set to windowed: borderless); it doesn't change the option.
static int g_fullscreenKind = 1;

static bool inFullscreen()
{
    return IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) || IsWindowFullscreen();
}

// OBS capture in borderless fullscreen (WOTM_CAPTUREFIX, default 1). GLFW makes the borderless window with WS_POPUP and raylib sizes
// it exactly to the monitor: when focused, the driver (NVIDIA OpenGL) promotes the window to "fullscreen" and presents directly, outside
// DWM composition (independent flip). Unfocused, the image goes through DWM and OBS records it; focused, the new capture (Windows Graphics
// Capture) freezes on the last composited image and the old one (BitBlt) goes black. 1 = removes WS_POPUP (becomes WS_OVERLAPPED with no
// frame, as in the Processing/JOGL report); 2 = that plus the window 1 px taller than the monitor (the driver only promotes a window that
// covers the monitor exactly; the extra line is off screen); 0 = as raylib leaves it. No windows.h (it conflicts with raylib).
#ifdef _WIN32
extern "C" __declspec(dllimport) long long __stdcall GetWindowLongPtrW(void *hwnd, int index);
extern "C" __declspec(dllimport) long long __stdcall SetWindowLongPtrW(void *hwnd, int index, long long value);
extern "C" __declspec(dllimport) int __stdcall SetWindowPos(void *hwnd, void *after, int x, int y, int cx, int cy, unsigned flags);
static void captureFriendlyBorderless()
{
    const char *e = std::getenv("WOTM_CAPTUREFIX");
    const int mode = e && *e ? std::atoi(e) : 1;
    void *hwnd = GetWindowHandle();
    if (mode <= 0 || !hwnd)
        return;
    constexpr int kGwlStyle = -16;
    constexpr long long kWsPopup = 0x80000000LL;
    constexpr unsigned kSwpNoSize = 0x1, kSwpNoMove = 0x2, kSwpNoZorder = 0x4, kSwpNoActivate = 0x10, kSwpFrameChanged = 0x20;
    const long long style = GetWindowLongPtrW(hwnd, kGwlStyle);
    SetWindowLongPtrW(hwnd, kGwlStyle, style & ~kWsPopup);   // WS_OVERLAPPED = 0: without WS_CAPTION it still has no frame
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, kSwpNoSize | kSwpNoMove | kSwpNoZorder | kSwpNoActivate | kSwpFrameChanged);
    if (mode >= 2)
    {
        const int mon = GetCurrentMonitor();
        const Vector2 p = GetMonitorPosition(mon);
        SetWindowPos(hwnd, nullptr, static_cast<int>(p.x), static_cast<int>(p.y), GetMonitorWidth(mon), GetMonitorHeight(mon) + 1,
                     kSwpNoZorder | kSwpNoActivate);
    }
    std::fprintf(stderr, "[native] borderless fullscreen: style 0x%llx -> 0x%llx%s (WOTM_CAPTUREFIX=%d, for OBS)\n",
                 static_cast<unsigned long long>(style), static_cast<unsigned long long>(style & ~kWsPopup), mode >= 2 ? ", +1 px tall" : "",
                 mode);
}
#else
static void captureFriendlyBorderless() {}   // the driver promotion and capture problem above is Windows-only (DWM)
#endif

// Fullscreen on the window's monitor (monitor aspect ratio; with a fixed WOTM_ASPECT the frame gets bars) or back to the window.
static void setFullscreen(bool on)
{
    if (on == inFullscreen())
        return;
    if (on && g_fullscreenKind == 2)
    {
        // raylib 5.5's ToggleFullscreen asks the monitor for a mode at the window's current size: so first the window becomes the native resolution
        const int mon = GetCurrentMonitor();
        SetWindowSize(GetMonitorWidth(mon), GetMonitorHeight(mon));
        ToggleFullscreen();
        return;
    }
    if (on)
    {
        ToggleBorderlessWindowed();
        ClearWindowState(FLAG_WINDOW_TOPMOST);   // raylib 5.5 keeps the borderless window always on top (GLFW_FLOATING)
        captureFriendlyBorderless();
#ifdef __APPLE__
        wotmMacHideMenuBarAndDock(true);
#endif
        return;
    }
    if (IsWindowFullscreen())
        ToggleFullscreen();   // comes back at the monitor's size
    else
    {
        ToggleBorderlessWindowed();
#ifdef __APPLE__
        wotmMacHideMenuBarAndDock(false);
#endif
    }
    fitWindow();   // raylib returns to the previous size, which is the runtime's 960x720 (or the monitor's) when the session opened fullscreen
}

// WOTM_MONITOR=<n>: the window (and fullscreen) goes to raylib monitor n; without it, the monitor the window opened on. Runs before
// anything that reads the current monitor (present rate, frame height, fullscreen). The monitors are logged so you can find the number.
static void moveToChosenMonitor()
{
    const char *e = std::getenv("WOTM_MONITOR");
    const int n = GetMonitorCount();
    for (int i = 0; i < n; ++i)
    {
        const Vector2 p = GetMonitorPosition(i);
        std::fprintf(stderr, "[native] monitor %d: %s %dx%d at %.0f,%.0f%s\n", i, GetMonitorName(i), GetMonitorWidth(i), GetMonitorHeight(i), p.x, p.y,
                     i == GetCurrentMonitor() ? " (current)" : "");
    }
    if (!e || !*e)
        return;
    const int m = std::atoi(e);
    if (m < 0 || m >= n)
    {
        std::fprintf(stderr, "[native] WOTM_MONITOR=%d ignored: there are %d monitor(s)\n", m, n);
        return;
    }
    const Vector2 p = GetMonitorPosition(m);
    SetWindowPosition(static_cast<int>(p.x) + 40, static_cast<int>(p.y) + 40);
    std::fprintf(stderr, "[native] window on monitor %d (WOTM_MONITOR)\n", m);
}
// Video options already applied to the window (the window thread compares them with the current ones on every present)
static int g_appliedVideo[wotm::settings::kKeys] = {};

static void initWindowAspect()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    SetExitKey(KEY_NULL);   // raylib's Esc closed the game; closing is Alt+F4 or the window's X (Esc goes back in menus)
    for (int k = 0; k < wotm::settings::kKeys; ++k)
        g_appliedVideo[k] = wotm::settings::get(wotm::settings::Key(k));
    // PS2X_HOSTPROF_WIN=1 (with PS2X_HOSTPROF): the sampler watches this thread (the window's) instead of the EE's
    if (std::getenv("PS2X_HOSTPROF") && std::getenv("PS2X_HOSTPROF_WIN"))
        ::wotmHostProfWatchThisThread();
    if (!g_localCollect && !g_hideFps)   // replay (--vu1cmp): no real window, leave it as is
    {
        moveToChosenMonitor();
        initPresentRate();
    }
    const int disp = wotm::settings::get(wotm::settings::Display);
    if (disp == 2)
        g_fullscreenKind = 2;
    if (disp)
        setFullscreen(true);
    else
        fitWindow();
}

// Video options changed live ("recompiled options" panel, EE thread): applied here, on the window thread, on every present.
// Display: windowed, borderless or exclusive (switching kind goes through windowed); Rate/Vsync: the present pacing;
// Res/Aspect: the frame rebuilds itself on the next draw, and the window (outside fullscreen) goes back to the frame size.
static void applyVideoSettings()
{
    using namespace wotm::settings;
    if (g_localCollect || g_hideFps)
        return;
#ifdef __EMSCRIPTEN__
    fitCanvas();
#endif
    int now[kKeys];
    for (int k = 0; k < kKeys; ++k)
        now[k] = get(Key(k));
    if (now[Display] != g_appliedVideo[Display])
    {
        if (inFullscreen())
            setFullscreen(false);
        g_fullscreenKind = now[Display] == 2 ? 2 : 1;
        if (now[Display])
            setFullscreen(true);
        std::fprintf(stderr, "[settings] screen: %s\n", now[Display] == 2 ? "exclusive fullscreen" : now[Display] ? "borderless fullscreen" : "windowed");
    }
    if (now[Rate] != g_appliedVideo[Rate] || now[Vsync] != g_appliedVideo[Vsync])
        initPresentRate();
    if (now[Aspect] != g_appliedVideo[Aspect] && !inFullscreen())
        fitWindow();
    if (now[Res] != g_appliedVideo[Res] || now[Aspect] != g_appliedVideo[Aspect] || now[RenderScale] != g_appliedVideo[RenderScale])
        std::fprintf(stderr, "[settings] frame: %s lines x %d%% = %d, aspect %s\n", format(Res, now[Res]).c_str(), now[RenderScale], renderHeight(),
                     format(Aspect, now[Aspect]).c_str());
    if (now[Msaa] != g_appliedVideo[Msaa])
        std::fprintf(stderr, "[settings] MSAA: %d samples (the driver accepts up to %d)\n", now[Msaa], wotm::msaa::maxSamples());
    for (int k = 0; k < kKeys; ++k)
        g_appliedVideo[k] = now[k];
}

// F11 toggles between fullscreen and windowed (on every present, on the window thread; works in the menu, in movies and in fights).
// It changes the DISPLAY MODE option (and settings.ini), which applyVideoSettings applies: the panel and the file stay in sync.
// Fullscreen goes back to the last kind used (borderless or exclusive).
static void fullscreenKey()
{
    if (!g_localCollect && !g_hideFps && IsKeyPressed(KEY_F11))
    {
        namespace st = wotm::settings;
        st::set(st::Display, inFullscreen() ? 0 : g_fullscreenKind);
    }
    applyVideoSettings();
    wotmApplyAudioSettings();
    if (!g_localCollect)
        wotm_pad::mouseFrame();   // mouse for the modern camera (wotm_mouse.hpp)
}
} // namespace wotm_live
