// ABOUTME: The boot trace (each startup step on stderr and on the black screen until the first movie or stage) and the
// ABOUTME: overlay scale; included by wotm_live.inc (presentation: changing it keeps the simulation id).
// The debug and network overlays are sized in window pixels; in the browser the canvas is in device pixels, so they grow by the page's
// pixel ratio to keep their size on screen
static int overlayPx(int px)
{
#ifdef __EMSCRIPTEN__
    return static_cast<int>(std::lround(px * wotmWebPixelRatio()));
#else
    return px;
#endif
}

// Boot trace: from process start to the game's first movie or frame, each step goes to stderr with the time since start
// ("[boot]  3.21 s  disc: ...") and is written on the black screen. A step stuck for more than 3 s repeats in the log with the EE PC,
// to find the bottleneck on machines where the black screen lingers. Called from main.cpp, initialize/run, sceCdSearchFile and the IOP log.
#include <chrono>
#include <cstdarg>
#include <mutex>
namespace wotm_boot
{
inline const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
inline std::mutex mx;
inline std::string step = "starting";
inline double stepAt = 0.0;
inline std::atomic<bool> done{false}, presenting{false};
inline std::thread::id mainThread;
inline double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
// Windows Consolas (loaded on the window thread, the first time); without the file, raylib's default font
inline Font font()
{
    static Font f = [] {
        Font r = LoadFontEx("C:/Windows/Fonts/consola.ttf", 40, nullptr, 0);
        if (r.texture.id == 0)
            return GetFontDefault();
        SetTextureFilter(r.texture, TEXTURE_FILTER_BILINEAR);
        return r;
    }();
    return f;
}
inline void drawOverlay()
{
    std::string s;
    double at;
    {
        std::lock_guard<std::mutex> lk(mx);
        s = step;
        at = stepAt;
    }
    const double t = now();
    const float h = static_cast<float>(GetScreenHeight()), k = static_cast<float>(overlayPx(100)) / 100.f;
    DrawTextEx(font(), TextFormat("Loading... %.1f s", t), Vector2{16.0f * k, h - 54.0f * k}, 20.0f * k, 0.0f, LIGHTGRAY);
    DrawTextEx(font(), TextFormat("%s%s", s.c_str(), t - at >= 3.0 ? TextFormat("  (%.0f s in this step)", t - at) : ""),
               Vector2{16.0f * k, h - 28.0f * k}, 16.0f * k, 0.0f, GRAY);
}
} // namespace wotm_boot

void wotmBoot(const char *fmt, ...)
{
    if (wotm_boot::done.load(std::memory_order_relaxed))
        return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    for (size_t n = std::strlen(buf); n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '); --n)
        buf[n - 1] = '\0';   // the IOP printf comes with a line break
    // WOTM_BACKGROUND=1 (set by the check scripts): the window opens without taking the focus; 2: it opens hidden (checks that only
    // compare state, on a computer someone is using). The runtime calls wotmBoot right before InitWindow, and raylib's SetConfigFlags
    // adds to the flags already set (FLAG_WINDOW_RESIZABLE).
    if (!IsWindowReady())
    {
        const char *bg = std::getenv("WOTM_BACKGROUND");
        if (bg && bg[0] == '1')
            SetConfigFlags(FLAG_WINDOW_UNFOCUSED);
        else if (bg && bg[0] == '2')
            SetConfigFlags(FLAG_WINDOW_UNFOCUSED | FLAG_WINDOW_HIDDEN);
    }
    const double t = wotm_boot::now();
    {
        std::lock_guard<std::mutex> lk(wotm_boot::mx);
        if (wotm_boot::mainThread == std::thread::id())
            wotm_boot::mainThread = std::this_thread::get_id();
        wotm_boot::step = buf;
        wotm_boot::stepAt = t;
    }
    std::fprintf(stderr, "[boot] %6.2f s  %s\n", t, buf);
    std::fflush(stderr);
    // before the present loop (ELF, hooks) nobody draws: the main thread draws a frame with the step
    if (!wotm_boot::presenting.load(std::memory_order_relaxed) && IsWindowReady() && std::this_thread::get_id() == wotm_boot::mainThread)
    {
        BeginDrawing();
        ClearBackground(BLACK);
        wotm_boot::drawOverlay();
        EndDrawing();
    }
}

// Once per present, while boot isn't finished: writes the step on screen, repeats a stuck step in the log (with the EE PC) and
// ends the trace on the first movie; with no movie (WOTM_MATCH skips the intro), when the native layer loads the stage (wotmBootDone).
// g_frame and world don't work for this: both are already filled in before the intro.
static void wotmBootDone(const char *what)
{
    if (wotm_boot::done.load(std::memory_order_relaxed))
        return;
    wotmBoot("ready: %s", what);
    wotm_boot::done.store(true, std::memory_order_relaxed);
}
// The vsyncs per second in the warning show whether the wait is the virtual clock running slowly (boot waits on vsyncs).
static void wotmBootPresent(uint32_t eePc, uint64_t vsync)
{
    if (wotm_boot::done.load(std::memory_order_relaxed))
        return;
    wotm_boot::presenting.store(true, std::memory_order_relaxed);
#ifdef WOTM_HAVE_FMV
    const wotm::fmv::Player &fp = wotm::fmv::Player::get();
    if (fp.active(wotm::fmv::Player::Full) || fp.active(wotm::fmv::Player::Screen))
        return wotmBootDone("first movie");
#endif
    static double s_lastBeat = 0.0;
    static uint64_t s_lastVsync = 0;
    const double t = wotm_boot::now();
    if (s_lastBeat == 0.0)
    {
        s_lastBeat = t;
        s_lastVsync = vsync;
    }
    std::string s;
    double at;
    {
        std::lock_guard<std::mutex> lk(wotm_boot::mx);
        s = wotm_boot::step;
        at = wotm_boot::stepAt;
    }
    if (t - at >= 2.0 && t - s_lastBeat >= 2.0)
    {
        const double rate = double(vsync - s_lastVsync) / (t - s_lastBeat);
        std::fprintf(stderr, "[boot] %6.2f s  ... still in \"%s\" for %.1f s (EE PC 0x%06x, vsync %llu, %.0f/s)\n", t, s.c_str(), t - at,
                     eePc, (unsigned long long)vsync, rate);
        std::fflush(stderr);
        s_lastBeat = t;
        s_lastVsync = vsync;
    }
    wotm_boot::drawOverlay();
}
