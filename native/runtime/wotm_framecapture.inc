// ABOUTME: What the window draws, collected on the EE thread: the HUD, text and fade hooks, the chase camera, the scene and
// ABOUTME: frame capture and the damage numbers; included by wotm_live.inc (presentation: keeps the simulation id).
#include "wotm_frameshots.hpp"   // WOTM_FRAMESHOTS: which presented frames to capture (frameShot)
#include "wotm_parallel.hpp"     // the chase pool: followed chase seats collected beside the game's thread
#ifdef __EMSCRIPTEN__
#include <emscripten/em_js.h>
// WOTM_FRAMESHOTS in the browser: the page can't read the game's files, so the frame goes to window.wotmFrameShots[want] (the present
// runs on the page's thread), for tools/browser_mp_test/drawbench.mjs --frameshots
EM_JS(void, wotm_web_frameshot, (unsigned want, unsigned frame, const unsigned char *rgba, int w, int h), {
    (globalThis.wotmFrameShots = globalThis.wotmFrameShots || {})[want] = {frame: frame, w: w, h: h, rgba: HEAPU8.slice(rgba, rgba + w * h * 4)};
});
#endif
namespace wotm_live
{
// Frame interpolation (INTERPOLATE FRAMES option, WOTM_INTERP; NATIVO.md, "Presentation rate"): a clock shared by the
// two threads (Snapshot::hostT stamp) and the per-sphere culling margin, which the window turns on and the capture reads (Scene::cullMargin)
static double hostNow()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static std::atomic<bool> g_interpCull{false};
static constexpr double kFieldSec = 1.001 / 60.0;   // one NTSC field (the display clock follows the real cadence through the filter)
// replay with several files in one run: the next wotmDrawNative restarts the present from scratch (scene, resources, previous frame),
// like in a new process; without this a file inherited the previous one's state when the stage was the same
static bool g_replayFresh = false;
// replay: big-screen movie texture taken from the snapshot's VRAM (no player; wotm_vu1check.inc); 0 = none
static unsigned (*g_replayMovieTex)() = nullptr;
static State *g_state = nullptr;      // the present's (wotmDrawNative), for the photos (wotm_foto.inc)
// The last native frame drawn (the window's, without the FPS counter on top) to a PNG
static bool exportFrame(const char *path)
{
    if (!g_state || g_state->rts[g_state->cur].id == 0)
        return false;
    Image img = LoadImageFromTexture(g_state->rts[g_state->cur].texture);
    ImageFlipVertical(&img);
    const bool ok = ExportImage(img, path);
    UnloadImage(img);
    return ok;
}
// WOTM_FRAMESHOTS: the last native frame drawn as raw RGBA, top row first, captured for the listed fight frame `want` while the presented
// frame is `frame`. Natively to frameshot_<want>_<frame>_<w>x<h>.rgba in the current folder; in the browser to window.wotmFrameShots
static bool frameShot(uint32_t want, uint32_t frame)
{
    if (!g_state || g_state->rts[g_state->cur].id == 0)
        return false;
    Image img = LoadImageFromTexture(g_state->rts[g_state->cur].texture);
    ImageFlipVertical(&img);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    const size_t bytes = size_t(img.width) * size_t(img.height) * 4;
    bool ok = img.data != nullptr;
#ifdef __EMSCRIPTEN__
    if (ok) wotm_web_frameshot(want, frame, static_cast<const unsigned char *>(img.data), img.width, img.height);
#else
    char name[96];
    std::snprintf(name, sizeof name, "frameshot_%u_%u_%dx%d.rgba", want, frame, img.width, img.height);
    if (ok) {
        FILE *f = std::fopen(name, "wb");
        ok = f && std::fwrite(img.data, 1, bytes, f) == bytes;
        if (f) std::fclose(f);
    }
#endif
    UnloadImage(img);
    return ok;
}
// Loaded resources (level and monsters), as shown in the [native] resources log line
static std::string resources() { return g_state ? g_state->rtxPath : std::string(); }
// Fades of the frame being built (EE thread): the emitter hooks (wotm_overrides.cpp) read the freshly built packet;
// wotmCaptureFrame passes them to the snapshot. Shell::FadeScreen is its own loop (no timerWaitForMinUpdateRate, so no
// capture): while it runs, the present reads its packet live (the loop only rewrites the alpha); the next capture turns it off.
// Without a redraw (b = false), the loop paints the fade again over the same buffer every field (two alternating buffers): in the
// current buffer the screen has already taken alphas a - 2·step, a - 4·step... since the start, and the darkening accumulates
// (Scene::drawScreenRects gets the equivalent alpha). g_shellFade: -1 = stopped; otherwise start | step << 8 | accumulate << 16.
static std::vector<wotm::ScreenRect> g_pendingRects;
// Per pending fade: 0 = sent directly (uiFadeScreen), 1 = in the gsPkt queue, 2 = queue already dispatched (DmaGsPktQueue). In
// fontDmaFontData, the state-2 ones go under the text (ScreenRect::underText).
static std::vector<uint8_t> g_pendingState;
// ScreenPolys HUD since the last capture: one quad per polyBuildPrim (wotmScreenPoly, wotm::screenPolyFromCall); the capture
// passes it to the snapshot.
static std::vector<wotm::TextQuad> g_pendingPolys;
// Health and energy bars over enemies (WOTM_ENEMYBARS mod, wotmBarRect) since the last capture: they go at the start of the
// frame's rectangles (the fades draw on top).
static std::vector<wotm::ScreenRect> g_pendingBars;
// Health icons since the last capture (wotmHudAnchor): the world point and the screen center; g_barAnchor = the one for the icon whose
// bars are being emitted now (wotmBarRect/wotmBarTex store it in ScreenRect::anchor)
static std::vector<wotm::HudAnchor> g_pendingAnchors;
// The HUD of the game views whose seats thin spectators follow (wotm_thin::seatHud: the server's copy only), since the last capture:
// each view's fades and health-icon quads moved to the whole screen, as that seat's player sees them; the capture gives them to that
// view's snapshot
static std::vector<wotm::ScreenRect> g_pendingViewRects[4];
static std::vector<wotm::TextQuad> g_pendingViewPolys[4];
static int g_barAnchor = -1;
// colorQuad of the highlighted pick-ups as enableHighlights left it, before hier (Scene::csColorAtDraw); the capture passes them to the collection.
static std::vector<wotm::Scene::CsColorAtDraw> g_pendingCsColor;
static std::atomic<int> g_shellFade{-1};
// Rectangle and color of the Shell::FadeScreen in progress (wotmShellFade, on entry) and the alpha the loop wrote last (wotmShellFadeStep).
static std::mutex g_shellFadeM;
static wotm::ScreenRect g_shellFadeRect{};
static std::atomic<int> g_shellFadeA{0};
static int g_shellFadeStart = 0, g_shellFadeEnd = 0, g_shellFadeStep = 0, g_shellFadeDir = 1, g_shellFadeSteps = 0;   // EE thread
// Game text through the font hooks (wotm::FontText; EE thread). The text of the last fontDmaFontData goes to g_textSent, which the
// present reads on every draw (as it used to read fontPacket live: dialog loops that skip the capture also update it).
static wotm::FontText g_font;
static std::mutex g_textM;
static std::vector<wotm::TextQuad> g_textSent;   // guarded by g_textM
static std::vector<wotm::TextQuad> g_viewText[4];   // the latest text of each view (split screen; a followed seat's), EE thread
static std::atomic<bool> g_textHooked{false};    // some fontDmaFontData went through the hook
// Live text (hooks); false in replay (--vu1cmp: no game, the text comes from the snapshot's fontPacket) or before the first frame.
static bool liveText(std::vector<wotm::TextQuad> &out)
{
    if (g_localCollect || !g_textHooked.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> lk(g_textM);
    out = g_textSent;
    return true;
}
// The latest text of game view `view` (0 to 3) on the whole screen (wotm_thin.inc: a followed seat's frame), EE thread
static void viewText(int view, std::vector<wotm::TextQuad> &out)
{
    out = view >= 0 && view < 4 ? g_viewText[view] : std::vector<wotm::TextQuad>{};
}
// A thin spectator's text (wotm_thin.inc): the server copy's, frame by frame, in place of the font hooks' (its own game is stopped)
static void setLiveText(std::vector<wotm::TextQuad> text)
{
    std::lock_guard<std::mutex> lk(g_textM);
    g_textSent = std::move(text);
    g_textHooked.store(true, std::memory_order_relaxed);
}
// Presentation-only 20% speed-up after stream-first promotion (wotm_present_speedup.hpp, EE thread only): buffers game frames + text
// + compact particle ranges while Holding (never holding 32 MB shadowRam pool slots), then drains from the frame after the last stream
// frame drawn by skipping 1 presented frame in 5 until caught up.
struct SpeedupFrame
{
    wotm::Snapshot snap;
    std::vector<wotm::TextQuad> text;
    wotm::speedup::CompactFx fxCopy;
    std::vector<wotm::FxSystem> fxAll;
    bool multiFx = false;
};
static wotm::speedup::Queue<SpeedupFrame> g_speedup;
static std::vector<wotm::TextQuad> g_heldText;
static std::atomic<bool> g_speedupActive{false};
static unsigned g_nullFxPresent = 0u;

// Materializes a queued frame's compact particle ranges directly into a claimed Particles::shadowRam pool buffer right before
// publishing (no extra 32 MB scratch buffer, and never holding pool slots inside the buffered queue).
static void materializeSpeedupFx(SpeedupFrame &f)
{
    const std::vector<wotm::FxSystem> &systems = f.multiFx ? f.fxAll : f.snap.fx;
    if (systems.empty())
        return;
    f.snap.fxRam = wotm::Particles::shadowRamFill(
        wotm::Particles::kShadowBytes,
        [&](uint8_t *dst, size_t sz) { f.fxCopy.unpack(dst, sz); },
        f.fxCopy.hasPrevMats ? f.fxCopy.prevMats : nullptr);
    f.snap.fxRamSize = f.snap.fxRam ? wotm::Particles::kShadowBytes : 0u;
    if (!f.snap.fxRam)
    {
        ++g_nullFxPresent;
        f.snap.fx.clear();
        for (auto &vs : f.snap.views)
            if (vs)
                vs->fx.clear();
        if (f.snap.chase)
            f.snap.chase->fx.clear();
    }
    for (auto &vs : f.snap.views)
        if (vs)
        {
            vs->fxRam = f.snap.fxRam;
            vs->fxRamSize = f.snap.fxRamSize;
        }
    if (f.snap.chase)
    {
        f.snap.chase->fxRam = f.snap.fxRam;
        f.snap.chase->fxRamSize = f.snap.fxRamSize;
    }
}

static void startSpeedup(bool haveStreamG, uint32_t lastG)
{
    g_nullFxPresent = 0u;
    const bool active = g_speedup.start(haveStreamG, lastG);
    g_speedupActive.store(active, std::memory_order_release);
    if (active)
    {
        const auto &st = g_speedup.stats();
        if (g_speedup.waitingPast())
            std::fprintf(stderr, "[thin] stream-first: presentation waiting for game g_frame > %u (live g_frame %u)\n", lastG, st.liveG);
        else
            std::fprintf(stderr, "[thin] stream-first: presentation speed-up starting from g_frame %u (%zu frame(s) behind live g_frame %u, after stream g_frame %u)\n",
                         st.firstG, st.initialLag, st.liveG, lastG);
    }
    else if (haveStreamG)
        std::fprintf(stderr, "[thin] stream-first: presentation already at live frame (stream g_frame %u), direct switch\n", lastG);
}
static void clearSpeedup()
{
    g_speedup.clear();
    g_speedupActive.store(false, std::memory_order_release);
    g_heldText.clear();
    g_nullFxPresent = 0u;
}
static void publishFontText(std::vector<wotm::TextQuad> &q)
{
    if (wotmStreamFirstHidden() || g_speedup.active())
    {
        g_heldText = std::move(q);
        return;
    }
    std::lock_guard<std::mutex> lk(g_textM);
    g_textSent.swap(q);
    g_textHooked.store(true, std::memory_order_relaxed);
}
// Stage load (Shell::LoadLevelFiles until rtMain is entered): on the PS2 the screen holds on the last frame of the LOAD card (the
// load bar is drawn straight into the frame, without hier) and Shell::FadeScreen without a redraw only darkens it. Native can't redraw
// the card in the meantime: RAM already has the new level, and loadResources swaps the textures for its own (the card came out with some
// random level texture, like the green power-up glow in CENTRAL). While it holds, the capture publishes nothing and the
// present repeats the last frame drawn, with the Shell::FadeScreen fade on top (wotmDrawFrozen).
static std::atomic<bool> g_loadFreeze{false};
// Moving average of one redraw's time in the present (ms, starting from 0): interpolation is suspended if it doesn't fit in the period
static double g_drawMs = 0.0;

// Shell::FadeScreen fade in progress (g_shellFade): the entry rectangle with the current step's alpha; when accumulating, the
// equivalent alpha in the current buffer.
static bool shellFadeRect(wotm::ScreenRect &r)
{
    const int sf = g_shellFade.load(std::memory_order_relaxed);
    if (sf < 0)
        return false;
    {
        std::lock_guard<std::mutex> lk(g_shellFadeM);
        r = g_shellFadeRect;
    }
    r.a = static_cast<uint8_t>(std::min(255, std::max(0, g_shellFadeA.load(std::memory_order_relaxed))));
    const int start = sf & 0xFF, step = (sf >> 8) & 0xFF;
    if ((sf >> 16) && step > 0)
    {
        float keep = 1.f;   // fraction of the scene left in the current buffer
        for (int a = r.a; a >= start; a -= 2 * step)
            keep *= 1.f - std::min(a, 0x80) / 128.f;
        r.a = static_cast<uint8_t>(std::lround((1.f - keep) * 0x80));
    }
    return true;
}
} // namespace wotm_live

void wotmLoadFreeze(bool on)
{
    wotm_live::g_loadFreeze.store(on, std::memory_order_relaxed);
    if (on)
    {   // snapshot not drawn yet: it reads RAM from before the load, but would be drawn after it
        wotm_live::Capture &c = wotm_live::capture();
        std::lock_guard<std::mutex> lk(c.m);
        c.drop();
    }
}

// Exit of LevelPickups::enableHighlights (EE thread): records the colorQuad of the _cs of each player's highlighted pick-up
// (the first 4 m_monsters; highlightList[monster+0x28] -> node -> Pickup -> cs +0xC). All at once because, in split screen, one
// player's call returns the other's pick-up at 1; the last value wins.
void wotmPickupHighlights(const uint8_t *rdram)
{
    if (!rdram)
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    for (uint32_t j = 0; j < 4; ++j)
    {
        const uint32_t m = ram.u32(wotm::sym::shellGame + 0x120380 + 4 * j) & 0x1FFFFFFFu;   // m_monsters[j]
        if (!ram.ok(m, 0x2C))
            continue;
        const uint32_t idx = ram.u32(m + 0x28);
        if (idx >= 16)
            continue;
        const uint32_t node = ram.u32(wotm::sym::x_12LevelPickups_s_highlightPickup + 4 * idx) & 0x1FFFFFFFu;
        const uint32_t pk = ram.ok(node) ? ram.u32(node) & 0x1FFFFFFFu : 0;
        const uint32_t cs = ram.ok(pk, 0x10) ? ram.u32(pk + 0xC) & 0x1FFFFFFFu : 0;
        if (!ram.ok(cs, 0x80))
            continue;
        wotm::Scene::CsColorAtDraw c{cs, {ram.f32(cs + 0x70), ram.f32(cs + 0x74), ram.f32(cs + 0x78), ram.f32(cs + 0x7C)}};
        auto &v = wotm_live::g_pendingCsColor;
        auto it = std::find_if(v.begin(), v.end(), [&](const wotm::Scene::CsColorAtDraw &e) { return e.cs == cs; });
        if (it != v.end())
            *it = c;
        else if (v.size() < 8)
            v.push_back(c);
    }
}

namespace wotm_live
{
static void pushRect(const wotm::ScreenRect &r, uint8_t state)
{
    if (g_pendingRects.size() >= 16)
        return;
    g_pendingRects.push_back(r);
    g_pendingState.push_back(state);
}
}
// WOTM_LOCALPLAYER with several views: the local player's view rectangle goes to the whole screen; the other views' are left out
// A followed seat's view (the server's copy) keeps its rectangle too, on the whole screen, apart (g_pendingViewRects)
static bool viewRectToLocal(const wotm::Ram &ram, int view, wotm::ScreenRect &r)
{
    if (wotm_live::localView() < 0 || !wotm::readViewCtx(ram, 0).shared())
        return true;
    const bool local = view == wotm_live::localView();
    if (!local && !wotm_thin::seatHud(view))
        return false;
    const wotm::ViewCtx vc = wotm::readViewCtx(ram, view);
    vc.toFull(r.x0, r.y0);
    vc.toFull(r.x1, r.y1);
    if (!local)
        wotm_live::g_pendingViewRects[view].push_back(r);
    return local;
}
// Black fade of the whole view, from the emitter's arguments: rtFadeScreen(view, amount) and uiFadeScreen(amount) write alpha
// 0x80 - amount (32 bits); TheGame's fades, its level. queued: goes through the gsPkt queue (AddCallToQueue), otherwise sent directly.
void wotmFadeView(const uint8_t *rdram, int view, uint32_t alpha, bool queued)
{
    wotm::ScreenRect r{};
    if (rdram && wotm::viewFadeRect(wotm::Ram{rdram, PS2_RAM_SIZE}, view, 0, 0, 0, alpha, r) &&
        viewRectToLocal(wotm::Ram{rdram, PS2_RAM_SIZE}, view, r))
        wotm_live::pushRect(r, queued ? 1 : 0);
}
// The 3-MILE power plant flash (threeMileDrawFlash, called by threeMileUpdateCountDown and threeMileUpdateTransition): white SPRITE
// over the current view (viewCurView), ALPHA_1 0x44, alpha = threeMileFlashAlpha (0x80 = 1.0), through the gsPkt queue. Read on entry:
// the packet carries the alpha from before the update that comes after the call.
void wotmThreeMileFlash(const uint8_t *rdram)
{
    if (!rdram)
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    const uint32_t a = ram.u32(wotm::sym::threeMileFlashAlpha);
    // retail draws only in the current view (at 0: threeMileUpdateCountDown runs once per frame); here in every view
    const int views = std::clamp(int32_t(ram.u32(wotm::sym::viewNumViews)), 1, 4);
    for (int v = 0; v < views && a; ++v)
        if (wotm::ScreenRect r{}; wotm::viewFadeRect(ram, v, 0xFF, 0xFF, 0xFF, a, r) && viewRectToLocal(ram, v, r))
            wotm_live::pushRect(r, 1);
}
// Exit of TheGame::updateFadeOut / updateFadeOutAndIn: the fade level (+0x120450, already updated) in each view; from view 1
// onward only with no movie and no unified view, like their loop.
void wotmTheGameFade(const uint8_t *rdram, uint32_t self)
{
    if (!rdram)
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    self &= 0x1FFFFFFFu;
    const uint32_t g = ram.u32(wotm::sym::game) & 0x1FFFFFFFu;
    if (!ram.ok(self + 0x120450) || !ram.ok(g + 0x1203D8))
        return;
    const uint32_t level = ram.u32(self + 0x120450);
    const int views = int32_t(ram.u32(g + 0x1203D8));
    // with quadrants (3 and 4 players) the cutscene shows in every view (wotm_split4.inc), so the fade does too
    const bool quad = wotm::readViewCtx(ram, 0).h < 224.f;
    for (int v = 0; v < views && v < 5;)
    {
        wotmFadeView(rdram, v, level, true);
        if (++v >= views || (ram.u32(wotm::sym::moviePlaying) != 0 && !quad) || ram.u32(wotm::sym::gUseUnifiedView) != 0)
            break;
    }
}
// Menu letterbox bars (letterboxDmaData(alpha), sent by userintMain between hier(0,0) and hier(0,1)): two black SPRITEs of 24
// lines at the top and bottom of view 0, alpha fptoui(alpha * 128), no A+D (ALPHA_1 in effect). They go with the fades emitted before
// the text and the high-priority list (underText); they span the view's width, so in widescreen they go edge to edge of the window.
void wotmLetterbox(const uint8_t *rdram, float alpha)
{
    int cx, cy, w, h;
    if (!rdram || !wotm::viewGeom(wotm::Ram{rdram, PS2_RAM_SIZE}, 0, cx, cy, w, h))
        return;
    const float a = alpha * 128.f;
    const uint32_t ai = a > 0.f ? static_cast<uint32_t>(a) : 0u;
    const int x0 = cx - (w >> 1), top = cy - (h >> 1), bottom = cy + (h >> 1);
    wotm::ScreenRect r[2] = {wotm::fadeRect(x0, top, x0 + w, top + 24, 0, 0, 0, ai), wotm::fadeRect(x0, bottom - 24, x0 + w, bottom, 0, 0, 0, ai)};
    for (wotm::ScreenRect &x : r)
    {
        x.underText = true;
        wotm_live::pushRect(x, 3);   // already decided
    }
}
void wotmGsPktQueueSent()
{
    for (uint8_t &s : wotm_live::g_pendingState)
        if (s == 1) s = 2;
}
void wotmFontSent()
{
    for (size_t i = 0; i < wotm_live::g_pendingRects.size(); ++i)
        if (wotm_live::g_pendingState[i] == 2)
        {
            wotm_live::g_pendingRects[i].underText = true;
            wotm_live::g_pendingState[i] = 3;   // already decided
        }
}
void wotmFontInitPacket(uint32_t vram) { wotm_live::g_font.initPacket(vram); }
void wotmFontColor(const uint8_t *rdram, int font)
{
    if (rdram) wotm_live::g_font.setColor(wotm::Ram{rdram, PS2_RAM_SIZE}, font);
}
static int g_lastFontIdx = 0;   // font of the game's last glyph (in a fight, the "WINS" one): the one for the damage numbers
void wotmFontGlyph(const uint8_t *rdram, int font, int ch)
{
    if (rdram) wotm_live::g_font.glyph(wotm::Ram{rdram, PS2_RAM_SIZE}, font, ch);
    if (font == 0 || font == 1) g_lastFontIdx = font;
}
void wotmFontToEdge(bool on) { wotm_live::g_font.toEdge = on; }
// Split screen: rtMain sends each view's text in its own fontDmaFontData (view 0, then 1, and 2 and 3 with 3 and 4 players). What is
// published is all of them together: view 0 goes out with the others' latest text (one frame behind until each sends its own), so the
// present never catches only part of the HUD. A view that hasn't sent text since the previous view 0 (dialog: only 0) gets none.
void wotmFontDma(const uint8_t *rdram)
{
    std::vector<wotm::TextQuad> q;
    if (!rdram || !wotm_live::g_font.sent(wotm::Ram{rdram, PS2_RAM_SIZE}, q))
        return;
    auto &text = wotm_live::g_viewText;   // latest text of each view (split screen)
    static unsigned sentSince0 = 0;               // bits: views that sent text since view 0's last
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    const uint32_t view = ram.u32(wotm::sym::viewCurView);
    // WOTM_LOCALPLAYER (each player on their own PC): only the text of the local player's view, moved from their view to the whole
    // screen (the present shows only that view); players 5..8 have no game view, so no text. The pause dialog and cutscenes use the
    // whole screen (full view 0) and pass through as they are.
    if (const int local = wotm_live::localView(); local >= 0 && view < 4 && wotm::readViewCtx(ram, 0).shared())
    {
        const wotm::ViewCtx vc = wotm::readViewCtx(ram, int(view));
        for (wotm::TextQuad &t : q)
        {
            vc.textToFull(t.x0, t.y0);
            vc.textToFull(t.x1, t.y1);
        }
        text[view] = std::move(q);
        q = local < 4 ? text[local] : std::vector<wotm::TextQuad>{};
        wotm_live::publishFontText(q);
        return;
    }
    // Quadrants (3 and 4 players): the Hud lays out text as in a 224-line view, starting at the quadrant's top (the font adds the
    // view origin). What falls in the bottom half of that view (the "WINS" at y 200) moves up 224 - h, to the bottom of its own
    // quadrant, without resizing. Only when the other views also send text (the rtMain loop): the pause dialog comes only through
    // view 0, with the whole screen.
    static const bool splitLog = std::getenv("WOTM_SPLITLOG") != nullptr;
    static unsigned textLogN = 0;
    if (splitLog && view < 4 && ++textLogN % 240 < 4)
        std::fprintf(stderr, "[split] text view %u: %zu glyphs\n", view, q.size());
    static bool multi = false;
    if (view == 0)
        multi = (sentSince0 & ~1u) != 0;
    else if (view < 4)
        multi = true;
    if (multi && view < 4)
        if (const wotm::ViewCtx vc = wotm::readViewCtx(ram, int(view)); vc.h < 224.f)
        {
            const float top = vc.cy - 2048.f + 112.f - 0.5f * vc.h;
            float lowX = 1e9f;   // x of the bottom-half text (the "WINS"), for the log
            for (wotm::TextQuad &t : q)
                if (std::min(t.y0, t.y1) - top >= vc.h)
                {
                    t.y0 -= 224.f - vc.h;
                    t.y1 -= 224.f - vc.h;
                    lowX = std::min(lowX, std::min(t.x0, t.x1));
                }
            static float lastLowX[4] = {-1.f, -1.f, -1.f, -1.f};
            if (splitLog && lowX < 1e9f && lowX != lastLowX[view])
            {
                std::fprintf(stderr, "[split] wins view %u: x %.1f (before %.1f)\n", view, lowX, lastLowX[view]);
                lastLowX[view] = lowX;
            }
        }
    if (!wotm::readViewCtx(ram, 0).full() && view < 4)
    {
        if (view == 0)
        {
            for (int v = 1; v < 4; ++v)
                if (!(sentSince0 & (1u << v)))
                    text[v].clear();
            sentSince0 = 0;
        }
        sentSince0 |= 1u << view;
        text[view] = q;
        q = text[0];
        for (int v = 1; v < 4; ++v)
            q.insert(q.end(), text[v].begin(), text[v].end());
    }
    else
    {
        for (auto &t : text)
            t.clear();
    }
    wotm_live::publishFontText(q);
}
void wotmScreenPoly(const uint8_t *rdram, int src, int x, int y, uint32_t pd)
{
    wotm::TextQuad t;
    if (!rdram || wotm_live::g_pendingPolys.size() >= 256 || !wotm::screenPolyFromCall(wotm::Ram{rdram, PS2_RAM_SIZE}, src, x, y, pd, t))
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    // WOTM_LOCALPLAYER: only the quad of the local player's view (the one building it), at its place on the whole screen (wotmFontDma
    // does the same with the text)
    if (wotm_live::localView() >= 0 && wotm::readViewCtx(ram, 0).shared())
    {
        const uint32_t view = std::min(ram.u32(wotm::sym::viewCurView), 3u);
        const bool local = static_cast<int>(view) == wotm_live::localView();
        if (!local && !wotm_thin::seatHud(static_cast<int>(view)))
            return;
        wotm::readViewCtx(ram, static_cast<int>(view)).boxToFull(t.x0, t.y0, t.x1, t.y1);
        if (!local)   // a followed seat's (the server's copy): apart, for that view's snapshot
            return wotm_live::g_pendingViewPolys[view].push_back(t);
    }
    wotm_live::g_pendingPolys.push_back(t);
}
static float g_iconCx = 0.f, g_iconCy = 0.f;   // center of the last measured icon (wotmScreenPolyBox): the bars are attached to it
// Box (x0, y0, x1, y1, game screen 640 x 224) of the quad addPoly(src, x, y, pd) would build, without building it
bool wotmScreenPolyBox(const uint8_t *rdram, int src, int x, int y, uint32_t pd, float box[4])
{
    wotm::TextQuad t;
    if (!rdram || !wotm::screenPolyFromCall(wotm::Ram{rdram, PS2_RAM_SIZE}, src, x, y, pd, t))
        return false;
    box[0] = std::min(t.x0, t.x1);
    box[1] = std::min(t.y0, t.y1);
    box[2] = std::max(t.x0, t.x1);
    box[3] = std::max(t.y0, t.y1);
    g_iconCx = 0.5f * (box[0] + box[2]);
    g_iconCy = 0.5f * (box[1] + box[3]);
    return true;
}
static int g_barView = 0;         // view of the bar being built (wotmHealthIconShift, wotmBarView)
static wotm::ViewCtx g_barVctx;   // and its geometry (game views 0..3; wotmHealthIconShift)
void wotmBarView(int view)
{
    g_barView = wotm::hudedge::barView(view);
    g_barVctx = wotm::ViewCtx{};
}
// WOTM_LOCALPLAYER: the local player's view bar moves with its block's center (wotmHudAnchor, after the quadrant corrections) to that
// center's place on the whole screen, at the same size (wotm::hudedge::barsToFullShift)
static void barToLocal(float &x0, float &y0, float &x1, float &y1)
{
    if (g_barView < 4 && (g_barView == wotm_live::localView() || wotm_thin::seatHud(g_barView)))
    {
        float dx, dy;
        wotm::hudedge::barsToFullShift(g_barVctx.left(), g_barVctx.top(), g_barVctx.w, g_barVctx.h, g_iconCx, g_iconCy, dx, dy);
        x0 += dx;
        x1 += dx;
        y0 += dy;
        y1 += dy;
    }
}
// Cap on bar rectangles per frame: 59 to 68 per enemy (frame, cells, portrait, strips) for every enemy in each of the 4 quadrant
// views, built in view order, so a cap that runs out leaves the last views without bars (16 monsters take about 4,100; 30, 8,000)
constexpr size_t kMaxPendingBars = 8192;
constexpr size_t kMaxPendingAnchors = 128;   // health icons: one per enemy in each of the 4 views (29 enemies in 4 views take 116)
void wotmBarRect(float x0, float y0, float x1, float y1, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    barToLocal(x0, y0, x1, y1);
    if (wotm_live::g_pendingBars.size() < kMaxPendingBars)
    {
        wotm::ScreenRect s{x0, y0, x1, y1, r, g, b, a, false, static_cast<int8_t>(g_barView)};
        s.anchor = static_cast<int16_t>(wotm_live::g_barAnchor);
        wotm_live::g_pendingBars.push_back(s);
    }
}
// Health icon over a monster (EE thread, Hud::drawHealthIcon hook): projected world point (world, nullptr = none) and
// icon center on the game screen. With bars, the bars emitted next carry the index (until wotmHudAnchor(..., false) again) and
// are attached to this center (barToLocal), the block's after the quadrant corrections, not the game's raw icon center.
void wotmHudAnchor(const uint8_t *rdram, float cx, float cy, const float *world, bool bars)
{
    wotm_live::g_barAnchor = -1;
    if (bars)
    {
        g_iconCx = cx;
        g_iconCy = cy;
    }
    if (!world || !std::isfinite(world[0]) || !std::isfinite(world[1]) || !std::isfinite(world[2]) || wotm_live::g_pendingAnchors.size() >= kMaxPendingAnchors)
        return;
    wotm::HudAnchor h;
    h.x = cx;
    h.y = cy;
    for (int i = 0; i < 3; ++i) h.w[i] = world[i];
    h.view = static_cast<int8_t>(std::min<uint32_t>(wotm::Ram{rdram, PS2_RAM_SIZE}.u32(wotm::sym::viewCurView), 3u));
    if (bars) wotm_live::g_barAnchor = static_cast<int>(wotm_live::g_pendingAnchors.size());
    wotm_live::g_pendingAnchors.push_back(h);
}
void wotmHudAnchorEnd() { wotm_live::g_barAnchor = -1; }
// Rectangle with a resident .RTX texture (enemy portrait): the image's tex0 and the (u0, v0)-(u1, v1) region in texels
void wotmBarTex(float x0, float y0, float x1, float y1, uint64_t tex0, float u0, float v0, float u1, float v1)
{
    barToLocal(x0, y0, x1, y1);
    if (wotm_live::g_pendingBars.size() < kMaxPendingBars)
    {
        wotm::ScreenRect s{x0, y0, x1, y1, 255, 255, 255, 0x80, false, static_cast<int8_t>(g_barView)};   // white tint, opaque
        s.anchor = static_cast<int16_t>(wotm_live::g_barAnchor);
        s.tex0 = tex0;
        s.u0 = u0;
        s.v0 = v0;
        s.u1 = u1;
        s.v1 = v1;
        wotm_live::g_pendingBars.push_back(s);
    }
}
// Bars over the enemy: Hud::drawHealthIcon clamps the projected x (rx, GS pixels) between center - w/2 + 8 and center + w/2 - 16 of
// the view, its 4:3 width; in widescreen the bar stopped short of the edge (photos 2026-10-19_132149). Returns how much x changes
// with the same limit at the window's width (w/2 * wide) and records the current view for the rectangles that follow.
float wotmHealthIconShift(const uint8_t *rdram, float rx)
{
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    g_barView = static_cast<int>(std::min<uint32_t>(ram.u32(wotm::sym::viewCurView), 3u));
    const wotm::ViewCtx vc = wotm::readViewCtx(ram, g_barView);
    g_barVctx = vc;
    const float wide = std::max(1.f, wotm_live::capture().wide.load(std::memory_order_relaxed));
    if (!std::isfinite(rx)) return 0.f;
    const int x = static_cast<int>(rx > 0.f ? rx + 0.5f : rx - 0.5f);
    auto clampTo = [&](float hw) {
        const int lo = static_cast<int>(vc.cx - hw + 8.f), hi = static_cast<int>(vc.cx + hw - 16.f);
        return x < lo ? lo : (hi < x ? hi : x);
    };
    return static_cast<float>(clampTo(0.5f * vc.w * wide) - clampTo(0.5f * vc.w));
}
// Entry of Shell::FadeScreen(view, redraw, ..., r, g, b, start, end, step): the loop writes start, start +/- step... until it
// reaches end, one value per sceGsSyncV (wotmShellFadeStep); start == end draws nothing.
void wotmShellFade(const uint8_t *rdram, int view, uint32_t r, uint32_t g, uint32_t b, int start, int end, int step, bool redraw)
{
    wotm::ScreenRect rc{};
    if (!rdram || start == end || !wotm::viewFadeRect(wotm::Ram{rdram, PS2_RAM_SIZE}, view, r & 0xFF, g & 0xFF, b & 0xFF, 0, rc))
    {
        wotm_live::g_shellFade.store(-1, std::memory_order_relaxed);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(wotm_live::g_shellFadeM);
        wotm_live::g_shellFadeRect = rc;
    }
    wotm_live::g_shellFadeStart = start;
    wotm_live::g_shellFadeEnd = end;
    wotm_live::g_shellFadeStep = step;
    wotm_live::g_shellFadeDir = start < end ? 1 : -1;
    wotm_live::g_shellFadeSteps = 0;
    wotm_live::g_shellFadeA.store(start, std::memory_order_relaxed);
    const bool accumulate = !redraw && start < end;   // no redraw, going up: accumulates
    wotm_live::g_shellFade.store((start & 0xFF) | ((step & 0xFF) << 8) | (accumulate ? 1 << 16 : 0), std::memory_order_relaxed);
}
// Entry of the k-th sceGsSyncV of the Shell::FadeScreen loop (k starting at 0): the alpha on screen is what the loop just wrote,
// start +/- step * k; the next one is only written on the way back around.
void wotmShellFadeStep()
{
    using namespace wotm_live;
    g_shellFadeA.store(g_shellFadeStart + g_shellFadeDir * g_shellFadeStep * g_shellFadeSteps, std::memory_order_relaxed);
    ++g_shellFadeSteps;
}
// Return from that sceGsSyncV: if the loop continues, it writes the next value right away.
void wotmShellFadeStepDone()
{
    using namespace wotm_live;
    const int next = g_shellFadeStart + g_shellFadeDir * g_shellFadeStep * g_shellFadeSteps;
    if (g_shellFadeDir > 0 ? next < g_shellFadeEnd : next > g_shellFadeEnd)
        g_shellFadeA.store(next, std::memory_order_relaxed);
}

// The scene (objects, sky, HUD, high-priority list, shadows, light, camera and palettes) is collected at the exit of hier(0, 0)
// (wotmCaptureScene, wotm_overrides.cpp hook): the PS2 draws the objects with the traversal state, and the gameUpdate and
// animationRunGlobal that follow already leave the next frame's monsters, palettes and camera in RAM. Collecting everything at the end
// of the frame, the mesh came out one frame ahead of the eye lights (lens flare, whose list hier builds) and of the PS2 itself. Particles,
// flares, text and fades are still taken at the end of the frame (wotmCaptureFrame): the PS2's particleDraw comes after gameUpdate.
// Split screen (two players, viewToggleSplitScreen: views 0 and 1 side by side, 320 x 224 each): rtMain runs hier(v, 0) for
// each view in the same frame (view 1 already with view 0's gameUpdate applied). Each is taken at the exit of its hier, with its own
// camera, culling and sky (Scene::vctx); views 1 to 3 ride in view 0's snapshot (Snapshot::views). With 3 and 4 players (wotm_split4.inc)
// there are 3 or 4 views in 320 x 112 quadrants. In a grapple (gUseUnifiedView) view 0 becomes fullscreen again (viewGrappleConfig,
// viewport 5) and the present goes back to a single view.
namespace wotm_live
{
constexpr int kMaxViews = 4;
static wotm::Scene &captureScene(int view = 0)
{
    static wotm::Scene cap[kMaxViews];   // collection only (RAM -> items); textures and meshes stay with the present's Scene
    return cap[std::clamp(view, 0, kMaxViews - 1)];
}
// Players 5..16 on their own PC (localView 4..15): the game has 4 cameras and they are simulation state, so their view is a native
// chase camera, drawing only: behind the monster (forward = row 1 of the _cs matrix, on the ground plane) and well above it, looking at
// 60 above it (~55 degrees down; the game's camera follows at 300..450). The game's cameras are not queried (a guest call during capture
// would risk determinism); the eye stays out of buildings by reading their collision volumes from RAM, the same BSPs the game tests
// a camera's line of sight with (Scene::segmentBlocked, from the buildings the chase scene's last collection met): the eye is pulled
// toward the monster until nothing is between them (wotm::chasecam::pullIn). Position and target ease toward the desired ones per
// game frame (interpolation smooths between frames); a jump over 1500 (respawn) snaps. Its scene culls by its own view, not the game
// view's (chaseScene, wotm::chasecam::View): what it sees, with the angles widened for the drawing's interpolation and the widest
// screen, plus what is within reach of its eye around the monster (the buildings the next frame's pull-in tests).
constexpr float kChaseBack = 260.f, kChaseUp = 380.f, kChaseMargin = 25.f, kChaseWallMargin = 5.f, kChaseMinDist = 150.f;
constexpr float kChaseCullFovy = 1.2f, kChaseCullAspect = 2.4f, kChaseReachMargin = 200.f;
// A chase camera's state, one per seat 5 to 16 (k 0 to 11): where it is and looks, the stage its buildings were met in, how far from the
// monster its eye may look for buildings (the eye's and the wanted eye's distance plus a margin for a frame's moves), and since the last
// [chase] line the frames its eye was pulled in and its time in the building queries (sum and worst). A seat no longer drawn starts over
struct ChaseCam
{
    bool init = false;
    float pos[3] = {}, look[3] = {}, dir[2] = {0.f, 1.f}, reach = 0.f;
    uint32_t world = 0, frame = 0;
    unsigned pulled = 0;
    double avoidUs = 0, avoidWorstUs = 0;
};
static ChaseCam g_chaseCam[wotm::chasecam::kSeats];
// one per seat 5 to 16 (k 0 to 11): a local player's, or a seat thin spectators follow on the server's copy (wotm_thin.inc)
static wotm::Scene &chaseScene(int k)
{
    static wotm::Scene s[wotm::chasecam::kSeats];   // collection only, like captureScene
    return s[std::clamp(k, 0, wotm::chasecam::kSeats - 1)];
}
// The threads that collect the chase seats thin spectators follow, beside the game's thread (WOTM_CHASE_THREADS, 0 to 11; default
// wotm::ParallelFor::defaultThreads: on the headless server's copy with more than 2 cores, one fewer than the cores, at most 4; elsewhere
// none, every seat on the game's thread). The chase scenes are made first, so they outlive the pool's threads at exit
static wotm::ParallelFor &chasePool()
{
    static wotm::ParallelFor pool([] {
        chaseScene(0);
        if (const char *e = std::getenv("WOTM_CHASE_THREADS"))
            return unsigned(std::clamp(std::atoi(e), 0, wotm::chasecam::kSeats - 1));
        return wotm::ParallelFor::defaultThreads(std::thread::hardware_concurrency(), wotmHeadless());
    }());
    return pool;
}
static wotm::GameCamera chaseCamera(const wotm::Ram &ram, uint32_t monster, float fovy, int k)
{
    ChaseCam &cc = g_chaseCam[std::clamp(k, 0, wotm::chasecam::kSeats - 1)];
    bool &init = cc.init;
    float(&pos)[3] = cc.pos, (&look)[3] = cc.look, (&dir)[2] = cc.dir;
    wotm::GameCamera c;
    const uint32_t cs = ram.u32(monster + 0xC);   // Monster::m_cs
    if (!ram.ok(cs, 0x60))
        return c;
    float p[3];
    for (int i = 0; i < 3; ++i)
        p[i] = ram.f32(cs + 0x10 + 4u * uint32_t(i));   // _cs::trans
    const float fx = ram.f32(cs + 0x30), fy = ram.f32(cs + 0x34), fn = std::sqrt(fx * fx + fy * fy);   // _cs::mat row 1 (forward)
    if (fn > 1e-3f)
        dir[0] = fx / fn, dir[1] = fy / fn;
    float want[3] = {p[0] - dir[0] * kChaseBack, p[1] - dir[1] * kChaseBack, p[2] + kChaseUp};
    const float wantLook[3] = {p[0], p[1], p[2] + 60.f};
    wotm::Scene &scene = chaseScene(k);
    {   // the buildings it remembers are the last stage's after a load (a new world, or the frame count starting over)
        uint32_t &world = cc.world, &frame = cc.frame;
        const uint32_t wc = ram.u32(wotm::addr::world), entry = ram.ok(wc, 4) ? ram.u32(wc) : 0, g = ram.u32(wotm::sym::g_frame);
        if (entry != world || g < frame)
            scene.blockers.clear();
        world = entry;
        frame = g;
    }
    const auto blocked = [&](const float a[3], const float b[3]) { return scene.segmentBlocked(ram, a, b); };
    const float open[3] = {want[0], want[1], want[2]};
    const auto avoidStart = std::chrono::steady_clock::now();
    wotm::chasecam::pullIn(wantLook, want, kChaseMargin, kChaseMinDist, blocked);
    cc.pulled += std::memcmp(open, want, sizeof open) != 0;
    const float jx = want[0] - pos[0], jy = want[1] - pos[1], jz = want[2] - pos[2];
    if (!init || jx * jx + jy * jy + jz * jz > 1500.f * 1500.f)
    {
        std::memcpy(pos, want, sizeof pos);
        std::memcpy(look, wantLook, sizeof look);
        init = true;
    }
    for (int i = 0; i < 3; ++i)
    {
        pos[i] += (want[i] - pos[i]) * 0.2f;
        look[i] += (wantLook[i] - look[i]) * 0.4f;
    }
    // the way there may cross a building the target doesn't; a small margin, so an eye that eases into a wall and is put back
    // each frame stays at the wall instead of jumping back and forth by kChaseMargin
    wotm::chasecam::pullIn(wantLook, pos, kChaseWallMargin, kChaseMinDist, blocked);
    const auto dist = [&](const float e[3]) {
        const float d[3] = {e[0] - wantLook[0], e[1] - wantLook[1], e[2] - wantLook[2]};
        return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    };
    cc.reach = std::max(dist(open), dist(pos)) + kChaseReachMargin;
    {
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - avoidStart).count();
        cc.avoidUs += us;
        cc.avoidWorstUs = std::max(cc.avoidWorstUs, us);
    }
    float f[3] = {look[0] - pos[0], look[1] - pos[1], look[2] - pos[2]};
    const float n = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (!(n > 1e-3f))
        return c;
    for (int i = 0; i < 3; ++i)
    {
        c.pos[i] = pos[i];
        c.fwd[i] = f[i] / n;
    }
    // up = Z minus its component along forward
    c.up[0] = -c.fwd[2] * c.fwd[0];
    c.up[1] = -c.fwd[2] * c.fwd[1];
    c.up[2] = 1.f - c.fwd[2] * c.fwd[2];
    const float un = std::sqrt(c.up[0] * c.up[0] + c.up[1] * c.up[1] + c.up[2] * c.up[2]);
    for (float &u : c.up)
        u /= un;
    c.fovy = fovy;
    c.ok = true;
    return c;
}
static wotm::Snapshot g_sceneSnap[kMaxViews];   // scene from the last hier(v, 0), not yet published (EE thread)
static bool g_sceneFresh[kMaxViews] = {};
}

void wotmCaptureScene(const uint8_t *rdram, int view)
{
    wotm_live::Capture &c = wotm_live::capture();
    if (!rdram || !(c.on.load(std::memory_order_relaxed) || wotm_thin::recording()) || view < 0 || view >= wotm_live::kMaxViews)
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    const uint32_t wc = ram.u32(wotm::addr::world);
    if (!ram.ok(wc, 0x40) || !ram.ok(ram.u32(wc)))
        return;
    wotm::Scene &cap = wotm_live::captureScene(view);
    cap.wide = c.wide.load(std::memory_order_relaxed);
    cap.vctx = wotm::readViewCtx(ram, view);
    static const bool splitLog = std::getenv("WOTM_SPLITLOG") != nullptr;   // diagnostics: the captured view and its geometry
    if (splitLog)
    {
        const wotm::GameCamera gc = wotm::readGameCamera(ram, view);
        std::fprintf(stderr, "[split] g=%u view %d: def %08x viewport %d center %.0f,%.0f size %.0fx%.0f views=%u unified=%u camera %d at %.0f,%.0f,%.0f fovy %.1f\n",
                     ram.u32(wotm::sym::g_frame), view, ram.u32(wotm::addr::viewInfo + 0x14u * uint32_t(view) + 4),
                     static_cast<int32_t>(ram.u32(wotm::addr::viewInfo + 0x14u * uint32_t(view) + 8)), cap.vctx.cx, cap.vctx.cy, cap.vctx.w,
                     cap.vctx.h, ram.u32(wotm::sym::viewNumViews), ram.u32(wotm::sym::gUseUnifiedView), gc.ok, gc.pos[0], gc.pos[1], gc.pos[2],
                     gc.fovy);
    }
    cap.csColorAtDraw = wotm_live::g_pendingCsColor;   // pick-up tint written by this frame's enableHighlights (same as RAM now)
    cap.cullMargin = wotm_live::g_interpCull.load(std::memory_order_relaxed) ? 1.2f : 1.f;
    cap.collect(ram);
    wotm_live::g_sceneSnap[view] = cap.takeSnapshot(ram, ram.u32(wotm::sym::g_frame));
    wotm_live::g_sceneFresh[view] = true;
}

// A Shell::FadeScreen step with redraw (b = true: hier(0, 0) and sceGsSyncV per step, no timerWaitForMinUpdateRate): publishes that
// hier's scene without turning off the fade (g_shellFade, which the present draws on top). Without this the loading screen fade-in
// (DisplayLoadBackground) went by with no native frame and the LOAD card only appeared once already bright.
void wotmCaptureFadeStep(const uint8_t *rdram)
{
    if (!wotm_live::g_sceneFresh[0] || wotm_live::g_loadFreeze.load(std::memory_order_relaxed))
        return;
    for (bool &f : wotm_live::g_sceneFresh)
        f = false;
    wotm_live::Capture &c = wotm_live::capture();
    if (!rdram || !(c.on.load(std::memory_order_relaxed) || wotm_thin::recording()))
        return;
    wotm::Snapshot sn = std::move(wotm_live::g_sceneSnap[0]);
    sn.fx.clear();
    sn.sprites.clear();
    sn.flares = {};
    sn.screenRects.clear();
    sn.screenPolys.clear();
    sn.g = wotm::Ram{rdram, PS2_RAM_SIZE}.u32(wotm::sym::g_frame);
    sn.fields = wotm::Ram{rdram, PS2_RAM_SIZE}.u32(wotm::addr::fieldsAtFrameStart);
    sn.hostT = wotm_live::hostNow();
    std::lock_guard<std::mutex> lk(c.m);
    c.publish(std::move(sn));
}

bool wotmInPauseMenu();   // wotm_pausemenu.inc: the fight's pause dialog is up (EE thread)
namespace wotm_live {
// What the hooks queued for the frame being built since the last capture: the capture takes it, a rollback drops it (wotmCaptureDrop)
struct Pending {
    std::vector<wotm::ScreenRect> rects;   // the enemy bars first, then the fades
    std::vector<wotm::TextQuad> polys;
    std::vector<wotm::HudAnchor> anchors;
    std::vector<wotm::Scene::CsColorAtDraw> csColor;
    std::vector<wotm::ScreenRect> viewRects[kMaxViews];   // followed seats' views' fades and quads (g_pendingViewRects)
    std::vector<wotm::TextQuad> viewPolys[kMaxViews];
    bool haveScene = false;                // this frame's hier(0, 0) scene (g_sceneSnap[0])
    bool haveView[kMaxViews] = {};         // views 1 to 3 of this frame (split screen)
};
static Pending takePending()
{
    Pending p;
    p.rects.swap(g_pendingBars);
    p.rects.insert(p.rects.end(), g_pendingRects.begin(), g_pendingRects.end());
    g_pendingRects.clear();
    g_pendingState.clear();
    p.polys.swap(g_pendingPolys);
    p.anchors.swap(g_pendingAnchors);
    for (int v = 0; v < kMaxViews; ++v)
        p.viewRects[v].swap(g_pendingViewRects[v]), p.viewPolys[v].swap(g_pendingViewPolys[v]);
    p.csColor.swap(g_pendingCsColor);
    g_shellFade.store(-1, std::memory_order_relaxed);
    p.haveScene = g_sceneFresh[0];
    for (int v = 1; v < kMaxViews; ++v)
        p.haveView[v] = p.haveScene && g_sceneFresh[v];
    for (bool &f : g_sceneFresh)
        f = false;
    return p;
}
}

// A rollback goes back over frames already drawn (wotm_rollback.inc): what the hooks queued for the frame being built is dropped, and
// the redo's last frame queues it again for the next capture
void wotmCaptureDrop()
{
    wotm::Particles::consumeFlares();
    (void)wotm_live::takePending();
}

// The capture itself (wotmCaptureFrame, in wotm_live.inc, takes the menu logo out of RAM first)
static void wotmCollectFrame(const uint8_t *rdram)
{
    // the lens flare copy is valid only for this frame: the next one without particleDraw (menu, LOAD) has no flares
    struct ConsumeFlares { ~ConsumeFlares() { wotm::Particles::consumeFlares(); } } consumeFlares;
    wotm_live::Capture &c = wotm_live::capture();
    wotm_live::Pending pending = wotm_live::takePending();
    std::vector<wotm::ScreenRect> &rects = pending.rects;
    std::vector<wotm::TextQuad> &polys = pending.polys;
    std::vector<wotm::HudAnchor> &anchors = pending.anchors;
    std::vector<wotm::Scene::CsColorAtDraw> &csColor = pending.csColor;
    const bool haveScene = pending.haveScene;
    const bool *haveView = pending.haveView;
    if (!rdram || !(c.on.load(std::memory_order_relaxed) || wotm_thin::recording()) || wotm_live::g_loadFreeze.load(std::memory_order_relaxed))
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    const uint32_t wc = ram.u32(wotm::addr::world);
    if (!ram.ok(wc, 0x40) || !ram.ok(ram.u32(wc)))
        return;
    wotm::Scene &cap = wotm_live::captureScene();
    cap.wide = c.wide.load(std::memory_order_relaxed);
    wotm::Snapshot sn;
    std::vector<wotm::FxSystem> fxAll;   // systems from every view (a single shadow copy)
    bool multi = false;                  // the snapshot carries other views (Snapshot::views)
    if (haveScene) {   // scene from this frame's hier(0, 0); particles from now
        sn = std::move(wotm_live::g_sceneSnap[0]);
        cap.vctx = sn.vctx;
        cap.collectFx(ram);
        sn.fx = cap.fx.systems;
        sn.flares = cap.fx.flares;
        sn.sprites = cap.sprites;
        sn.screenPolys.clear();   // the frame's quads arrive through the polyBuildPrim hook (polys)
        sn.g = ram.u32(wotm::sym::g_frame);
        fxAll = sn.fx;
        for (int v = 1; v < wotm_live::kMaxViews; ++v) {   // split screen, quadrants, one view per player: particles culled per view
            if (!haveView[v] || !sn.vctx.shared())
                continue;
            auto vs = std::make_shared<wotm::Snapshot>(std::move(wotm_live::g_sceneSnap[v]));
            wotm::Scene &capv = wotm_live::captureScene(v);
            capv.wide = cap.wide;
            capv.vctx = vs->vctx;
            capv.collectFx(ram);
            vs->fx = capv.fx.systems;
            vs->flares = capv.fx.flares;
            vs->sprites = capv.sprites;
            vs->screenPolys = std::move(pending.viewPolys[v]);   // empty but for a followed seat's view (the server's copy)
            vs->screenRects = std::move(pending.viewRects[v]);
            vs->g = sn.g;
            for (const wotm::FxSystem &s : vs->fx)
                if (std::none_of(fxAll.begin(), fxAll.end(), [&](const wotm::FxSystem &e) { return e.base == s.base; }))
                    fxAll.push_back(s);
            sn.views[v - 1] = std::move(vs);
            multi = true;
        }
    } else {   // frame without hier(0, 0) (movie, load): everything from now
        cap.csColorAtDraw = std::move(csColor);
        cap.vctx = wotm::readViewCtx(ram, 0);
        cap.collect(ram);
        sn = cap.takeSnapshot(ram, ram.u32(wotm::sym::g_frame));
        sn.screenPolys.clear();   // same (takeSnapshot reads s_polyBuffer, which is for replay)
    }
    // particle positions, ages and packets at this instant: the present draws later, with the next particleMove already
    // running (snapshot count with live data = the packet terminator read as a particle; 09_magmo_impacto.md)
    // split screen and quadrants: each view's matrix in the previous particleDraw (viewPrevMat already has this frame's; the earlier one
    // is kept here)
    // players 5..16: the whole scene (without the game views' culling) with the chase camera; its particles go into the shadow copy
    // and project with view 0's matrix swapped for the chase camera's (Snapshot::fxCam, Scene::aimFxRam)
    // (a local player's of seat 5 to 16, and on the server's copy every such seat a thin spectator follows: wotm_thin::g_chase)
    // Each chase seat's camera, collection and snapshot read guest RAM and touch only that seat's scene and camera, so the seats thin
    // spectators follow are collected on the chase pool's threads (WOTM_CHASE_THREADS) while this thread waits: the game does not run
    // meanwhile. The local player's seat stays on this thread (its snapshot publishes the page's result and voice cells, which only
    // this thread writes). The results are then taken in seat order, as one thread would.
    const int localChase = wotm_live::localView() >= 4 ? wotm_live::localView() - 4 : -1;
    struct ChaseOut { std::shared_ptr<wotm::Snapshot> ch; double ms = 0; };
    ChaseOut chaseOut[wotm::chasecam::kSeats];
    const auto collectChase = [&](int k) {
        const auto chaseAt = std::chrono::steady_clock::now();   // a followed seat's costs the copy this (wotm_thin::chaseDrawn)
        const uint32_t m = ram.u32(wotm::bigfight::monsterEntryAddr(wotm::sym::shellGame, uint32_t(4 + k)));   // TheGame::m_monsters[4 + k]
        if (ram.ok(m, 0x100))
        {
            wotm::Scene &cc = wotm_live::chaseScene(k);
            cc.wide = cap.wide;
            cc.fx.fovCull = false;
            cc.vctx = wotm::readViewCtx(ram, 0);
            // the camera before collection: its eye and the segment to the monster pick the transparent buildings (Scene::nativeEye)
            const wotm::GameCamera v0g = wotm::readGameCamera(ram, 0);
            const wotm::GameCamera chaseCam = wotm_live::chaseCamera(ram, m, v0g.ok ? v0g.fovy : 63.7f, k);
            cc.nativeEye.on = chaseCam.ok;
            cc.fovCull = chaseCam.ok;   // culled by its own view (without a camera, the whole stage)
            cc.chaseView = {};
            if (chaseCam.ok)
            {
                const uint32_t mcs = ram.u32(m + 0xC);
                for (int i = 0; i < 3; ++i)
                {
                    cc.nativeEye.eye[i] = chaseCam.pos[i];
                    cc.nativeEye.target[i] = ram.f32(mcs + 0x10 + 4u * uint32_t(i)) + (i == 2 ? 60.f : 0.f);   // the point it looks at
                }
                cc.chaseView = wotm::chasecam::view(chaseCam.pos, chaseCam.fwd, chaseCam.up, chaseCam.fovy * wotm_live::kChaseCullFovy,
                                                    wotm_live::kChaseCullAspect, cc.nativeEye.target, wotm_live::g_chaseCam[k].reach);
            }
            cc.collect(ram);
            auto ch = std::make_shared<wotm::Snapshot>(cc.takeSnapshot(ram, sn.g, k == localChase));
            const wotm::GameCamera v0 = ch->cam;   // view 0's camera, which is in the particles' shadow copy
            ch->cam = chaseCam;
            ch->hud.clear();
            ch->overlay.clear();
            ch->hp.clear();
            ch->hpOverlay.clear();
            ch->screenPolys.clear();
            ch->fxCam = v0;
            chaseOut[k].ch = std::move(ch);
        }
        chaseOut[k].ms = wotm_thin::msSince(chaseAt);
    };
    int pooled[wotm::chasecam::kSeats], nPooled = 0;
    for (int k = 0; k < wotm::chasecam::kSeats && haveScene; ++k)
    {
        if (k != localChase && !wotm_thin::chaseWanted(k))
            wotm_live::g_chaseCam[k] = {};   // drawn again later, it starts over at its monster
        else if (k == localChase)
            collectChase(k);
        else
            pooled[nPooled++] = k;
    }
    wotm_live::chasePool().run(unsigned(nPooled), [&](unsigned i) { collectChase(pooled[i]); });
    for (int k = 0; k < wotm::chasecam::kSeats && haveScene; ++k)
    {
        if (k != localChase && !wotm_thin::chaseWanted(k))
            continue;
        if (std::shared_ptr<wotm::Snapshot> &ch = chaseOut[k].ch)
        {
            const uint32_t m = ram.u32(wotm::sym::shellGame + 0x120380u + 4u * uint32_t(4 + k));
            wotm::Scene &cc = wotm_live::chaseScene(k);
            if (!multi)
                fxAll = sn.fx;
            for (const wotm::FxSystem &s : ch->fx)
                if (std::none_of(fxAll.begin(), fxAll.end(), [&](const wotm::FxSystem &e) { return e.base == s.base; }))
                    fxAll.push_back(s);
            multi = true;
            static unsigned loggedK[wotm::chasecam::kSeats] = {}, ghostFramesK[wotm::chasecam::kSeats] = {};   // frames with some building made transparent for that chase camera
            unsigned &logged = loggedK[k], &ghostFrames = ghostFramesK[k];
            ghostFrames += cc.ghosted > 0;
            if (k == localChase && ch->cam.ok && ++logged % 300u == 0)
            {
                const uint32_t cs = ram.u32(m + 0xC);
                const float dx = ch->cam.pos[0] - ram.f32(cs + 0x10), dy = ch->cam.pos[1] - ram.f32(cs + 0x14), dz = ch->cam.pos[2] - ram.f32(cs + 0x18);
                std::fprintf(stderr, "[chase] player %d: camera %.0f units from the monster, %zu objects in the scene (%u culled by its view), transparent building in %u and camera pulled in from a building in %u of 300 frames; building queries %.0f us per frame (worst %.0f, %zu buildings)\n",
                             5 + k, std::sqrt(dx * dx + dy * dy + dz * dz), ch->items.size(), cc.culled, ghostFrames, wotm_live::g_chaseCam[k].pulled,
                             wotm_live::g_chaseCam[k].avoidUs / 300.0, wotm_live::g_chaseCam[k].avoidWorstUs, cc.blockers.size());
                ghostFrames = 0;
                wotm_live::g_chaseCam[k].pulled = 0;
                wotm_live::g_chaseCam[k].avoidUs = wotm_live::g_chaseCam[k].avoidWorstUs = 0;
            }
            if (k == localChase)
                sn.chase = ch;
            if (wotm_thin::chaseWanted(k))
                wotm_thin::g_chase[k] = std::move(ch);
        }
        if (wotm_thin::chaseWanted(k))
            wotm_thin::chaseDrawn(chaseOut[k].ms);
    }
    static float prevMats[wotm_live::kMaxViews][16];
    static bool havePrev = false;
    const bool deferFx = wotmStreamFirstHidden() || wotm_live::g_speedup.active();
    wotm::speedup::CompactFx fxCopy;
    if (deferFx)
    {
        const std::vector<wotm::FxSystem> &fxList = multi ? fxAll : sn.fx;
        if (!fxList.empty())
        {
            const size_t shadowSz = wotm::Particles::shadowBytes(ram);
            wotm::Particles::forEachRange(wotm::Ram{ram.p, shadowSz}, fxList, false,
                                          [&](uint32_t a, uint32_t n, wotm::FxBytes) { fxCopy.add(ram.p, shadowSz, a, n); });
            if (multi && havePrev)
                fxCopy.setPrevMats(&prevMats[0][0]);
        }
    }
    else
    {
        sn.fxRam = wotm::Particles::shadowRam(ram, multi ? fxAll : sn.fx, multi && havePrev ? &prevMats[0][0] : nullptr);
        sn.fxRamSize = sn.fxRam ? wotm::Particles::shadowBytes(ram) : 0;
    }
    for (int k = 0; k < wotm_live::kMaxViews * 16; ++k)
        prevMats[k / 16][k % 16] = ram.f32(wotm::fxaddr::viewPrevMat + 4u * uint32_t(k));
    havePrev = true;
    for (auto &vs : sn.views)
        if (vs)
        {
            vs->fxRam = sn.fxRam;
            vs->fxRamSize = sn.fxRamSize;
        }
    if (sn.chase)
    {
        sn.chase->fxRam = sn.fxRam;
        sn.chase->fxRamSize = sn.fxRamSize;
    }
    sn.screenRects = std::move(rects);
    sn.screenPolys.insert(sn.screenPolys.end(), polys.begin(), polys.end());
    sn.anchors = std::move(anchors);
    sn.paused = wotmInPauseMenu();
    wotm_trainview::capture(ram);   // training mode: this frame's body hulls and capsules and health
    sn.fields = ram.u32(wotm::addr::fieldsAtFrameStart);   // interpolation timestamp (Snapshot::fields/hostT)
    sn.hostT = wotm_live::hostNow();
    for (auto &vs : sn.views)
        if (vs)
        {
            vs->fields = sn.fields;
            vs->hostT = sn.hostT;
        }
    if (sn.chase)
    {
        sn.chase->fields = sn.fields;
        sn.chase->hostT = sn.hostT;
    }
    wotm_thin::captured(sn, ram);   // thin spectators: the copy sends it, the round-trip check draws what came back (wotm_thin.inc)
    if (wotmStreamFirstHidden())
    {
        wotm_live::SpeedupFrame sf{std::move(sn), wotm_live::g_heldText, std::move(fxCopy), multi ? std::move(fxAll) : std::vector<wotm::FxSystem>{}, multi};
        wotm_live::g_speedup.buffer(sf.snap.g, std::move(sf));
        return;
    }
    if (wotm_live::g_speedup.active())
    {
        wotm_live::SpeedupFrame live{std::move(sn), wotm_live::g_heldText, std::move(fxCopy), multi ? std::move(fxAll) : std::vector<wotm::FxSystem>{}, multi};
        wotm_live::SpeedupFrame out;
        bool finished = false;
        const auto step = wotm_live::g_speedup.pushAndTake(live.snap.g, std::move(live), out, &finished);
        if (step == wotm::speedup::Queue<wotm_live::SpeedupFrame>::Step::Hold)
            return;   // game is still behind last stream frame: keep last stream frame on screen
        if (step == wotm::speedup::Queue<wotm_live::SpeedupFrame>::Step::Present)
        {
            wotm_live::materializeSpeedupFx(out);
            wotm_live::setLiveText(std::move(out.text));
            out.snap.hostT = wotm_live::hostNow();
            if (finished)
            {
                wotm_live::g_speedupActive.store(false, std::memory_order_release);
                const auto &st = wotm_live::g_speedup.stats();
                std::fprintf(stderr, "[thin] stream-first: presentation speed-up done (%zu frame(s) gained in %u presented, %u skipped, %u held, null_fx=%u)\n",
                             st.initialLag, st.presented, st.skipped, st.held, wotm_live::g_nullFxPresent);
                wotm_live::g_heldText.clear();
            }
            std::lock_guard<std::mutex> lk(c.m);
            c.publish(std::move(out.snap));
            return;
        }
    }
    std::lock_guard<std::mutex> lk(c.m);
    c.publish(std::move(sn));
}

// Damage numbers (WOTM_DAMAGEPOP mod): the EE thread sends each hit (wotmDamagePopup: world point, value, kind) and the window
// projects them with the native scene's camera, rising and fading over ~1 s. The digits are glyphs from the game font (the fight's
// "WINS" one, from the last fontBuildPrim): on arrival, the EE thread copies that font's cell and size (fonts[2], 0x38 each), the atlas
// mode and the TEX0 in effect, and the window builds the quads with the same math as FontText::glyph, tinted by the GS color (0x80 =
// 1.0): a hit is white, a thrown object or monster (1) orange, a special (2) cyan and a bit larger.
namespace wotm_live
{
struct DamageFont
{
    uint64_t tex0 = 0;
    bool rtx = false;              // .RTX atlas (16 columns starting at 0) or the boot one (8 columns starting at '!')
    uint16_t cellU = 0, cellV = 0; // cell in the atlas (+0/+2), 1/16 texel
    uint16_t gw = 0, gh = 0;       // glyph in the atlas (+4/+6)
    uint16_t sw = 0, sh = 0;       // glyph on screen (+8/+0xA), 1/16 GS pixel
};
struct DamagePopup
{
    float p[3];
    float amount;
    int kind;
    float dx;      // sideways offset, so consecutive numbers don't overlap
    double t0;     // window clock on arrival (GetTime)
    DamageFont font;
};
static std::mutex g_damageM;
static std::vector<DamagePopup> g_damageNew;   // from the EE thread, no t0 yet
static std::vector<DamagePopup> g_damageLive;  // window only
}
void wotmDamagePopup(const uint8_t *rdram, const float p[3], float amount, int kind)
{
    static uint32_t n = 0;
    if (!rdram)
        return;
    const wotm::Ram ram{rdram, PS2_RAM_SIZE};
    wotm_live::DamageFont f;
    const uint32_t fa = wotm::FontText::kFonts + 0x38u * uint32_t(g_lastFontIdx);
    f.tex0 = wotm_live::g_font.tex0;
    f.rtx = ram.u32(wotm::FontText::kAtlasMode) != 0;
    f.cellU = ram.u16(fa);
    f.cellV = ram.u16(fa + 2);
    f.gw = ram.u16(fa + 4);
    f.gh = ram.u16(fa + 6);
    f.sw = ram.u16(fa + 8);
    f.sh = ram.u16(fa + 0xA);
    if (!f.tex0 || !f.sw || !f.sh)
        return;
    std::lock_guard<std::mutex> lk(wotm_live::g_damageM);
    if (wotm_live::g_damageNew.size() < 64)
        wotm_live::g_damageNew.push_back(wotm_live::DamagePopup{{p[0], p[1], p[2]}, amount, kind, float(int(n++ % 5) - 2), 0.0, f});
}
double wotmDamageIdleSeconds();   // wotm_overrides.cpp: time since the last Monster::update
bool wotmPaused();                // wotm_foto.inc: the EE thread is held by F7 (or photo mode)
// The numbers' clock only runs while the game runs Monster::update: in the fight's pause (the menu doesn't set isPaused), in dialogs
// and on F7 they freeze in mid-air and resume from where they were on return. In the pause menu and dialogs they are hidden (they'd
// cover the list); on F7 they stay visible, for the photo.
// On the split screen, one call per view: its camera and its rectangle in the window (vw); the size follows the whole window.
static void drawDamagePopups(wotm::Scene &scene, const Camera3D &cam, int rw, int rh, Rectangle vw)
{
    const bool frozen = wotmDamageIdleSeconds() > 0.1;
    using namespace wotm_live;
    static double s_clock = 0.0, s_real = -1.0;
    const double real = GetTime();
    if (s_real >= 0.0 && !frozen)
        s_clock += std::min(real - s_real, 0.1);
    s_real = real;
    const double now = s_clock;
    {
        std::lock_guard<std::mutex> lk(g_damageM);
        for (DamagePopup &d : g_damageNew)
        {
            d.t0 = now;
            g_damageLive.push_back(d);
        }
        g_damageNew.clear();
    }
    constexpr double kLife = 1.1;
    g_damageLive.erase(std::remove_if(g_damageLive.begin(), g_damageLive.end(), [&](const DamagePopup &d) { return now - d.t0 > kLife; }),
                       g_damageLive.end());
    if (g_damageLive.empty() || (frozen && !wotmPaused()))
        return;
    const wotm::GsScreenRect gr = wotm::gsScreenRect(float(rw), float(rh));
    std::vector<wotm::TextQuad> quads;
    for (const DamagePopup &d : g_damageLive)
    {
        // behind the camera: don't draw
        const float v[3] = {d.p[0] - cam.position.x, d.p[1] - cam.position.y, d.p[2] - cam.position.z};
        const float f[3] = {cam.target.x - cam.position.x, cam.target.y - cam.position.y, cam.target.z - cam.position.z};
        if (v[0] * f[0] + v[1] * f[1] + v[2] * f[2] <= 0.f)
            continue;
        Vector2 s = GetWorldToScreenEx(Vector3{d.p[0], d.p[1], d.p[2]}, cam, int(vw.width), int(vw.height));
        if (s.x < 0.f || s.y < 0.f || s.x > vw.width || s.y > vw.height)
            continue;
        s.x += vw.x;
        s.y += vw.y;
        const float age = float(now - d.t0), k = age / float(kLife);
        // enters large and settles (0.15 s), rises ~7% of the height, fades out over the last third
        const float pop = age < 0.15f ? 1.f + 0.6f * (1.f - age / 0.15f) : 1.f;
        const float alpha = k < 0.66f ? 1.f : std::max(0.f, (1.f - k) / 0.34f);
        char txt[16];
        if (d.amount >= 9.95f || std::fabs(d.amount - std::round(d.amount)) < 0.05f)   // whole number without ".0"
            std::snprintf(txt, sizeof txt, "%d", int(d.amount + 0.5f));
        else
            std::snprintf(txt, sizeof txt, "%.1f", d.amount);
        // visible digit at ~2.6% of the frame height (x1.25 for a special): 80% of the previous text (measured at 720p); the glyph fills
        // ~70% of the quad (WINS)
        const float hPx = float(rh) * (0.033f / 0.7f) * pop * (d.kind == 2 ? 1.25f : 1.f);
        const float gy = hPx * 224.f / float(rh), scale = gy / (float(d.font.sh) / 16.f);
        const float gw = float(d.font.sw) / 16.f * scale;   // width of one glyph (640-wide units)
        const float advance = gw * 0.8f;                    // the font is wide (outline): glyphs touching, as in the HUD
        const int n = int(std::strlen(txt));
        const float cx = (s.x - gr.x0) * 640.f / gr.w + d.dx * gw * 0.6f, cy = s.y * 224.f / float(rh) - 224.f * 0.07f * k;
        float x = cx - 0.5f * (advance * float(n - 1) + gw);
        const float y = cy - 0.5f * gy;
        // GS color (0x80 = 1.0; above that brightens the glyph): a hit like the HUD text, a throw orange, a special cyan
        const uint8_t r = d.kind == 1 ? 0xFF : d.kind == 2 ? 0x50 : 0x80, g = d.kind == 1 ? 0x90 : d.kind == 2 ? 0xD0 : 0x80,
                      b = d.kind == 1 ? 0x20 : d.kind == 2 ? 0xFF : 0x80, a = uint8_t(0x80 * alpha);
        for (int i = 0; i < n; ++i, x += advance)
        {
            int c = int8_t(txt[i]), row, column, base;
            if (d.font.rtx) { row = c >> 4; column = c & 15; base = 0x10; }
            else { const int q = c - 0x21; row = q >> 3; column = q & 7; base = 8; }
            const float u0 = float(d.font.cellU * column + base) / 16.f, v0 = float(d.font.cellV * row + base) / 16.f;
            wotm::TextQuad t{};
            t.u0 = u0; t.v0 = v0; t.u1 = u0 + float(d.font.gw) / 16.f; t.v1 = v0 + float(d.font.gh) / 16.f;
            t.x0 = x; t.y0 = y; t.x1 = x + gw; t.y1 = y + gy;
            t.r = r; t.g = g; t.b = b; t.a = a;
            t.tex0 = d.font.tex0;
            quads.push_back(t);
        }
    }
    scene.drawQuads(quads, float(rw), float(rh));
}
