// ABOUTME: Thin spectators (docs/investigacoes/2026-12-06/thin-client): the captured frame's drawing recorded as bytes and played back,
// ABOUTME: the server's copy sending it (WOTM_THIN_STREAM), a spectator drawing it with no game (WOTM_THIN), a round-trip check (WOTM_THIN_SELFTEST).
#include "wotm_scenestream.hpp"
#include "wotm_net_scenezip.hpp"   // the round trip measures the frames packed as the server packs them for a thin spectator

// the match connection (wotm_overrides.cpp, wotm_sync::g_net): the copy's drawing out, a thin spectator's in
void wotmNetSendScene(uint32_t frame, const std::vector<uint8_t> &bytes);
bool wotmNetTakeScene(uint32_t &frame, std::vector<uint8_t> &bytes);
bool wotmNetRunning();
uint64_t wotmNetSceneWireBytes();      // a thin spectator's frames of drawing as they came, packed (MatchClient::sceneStats)
uint64_t wotmNetSceneUnopened();       // and whole frames that did not open

namespace wotm
{
// The field list of each struct the drawing reads (wotm_scenestream.hpp): the writer and the reader go through the same list. A field
// added to one of these structs must be added here, or a thin spectator draws without it (the sizes below stop the build until then)
template <class S, class T> using IfIs = std::enable_if_t<std::is_same_v<std::remove_const_t<S>, T>>;
template <class A> constexpr bool kReading = std::is_same_v<A, scenestream::In>;

// Quantized fields (exact back and forth after the first time, so the round-trip check compares bytes): a float as a half, a position
// in sixteenths of a unit; arrays element by element
template <class A, class F> void half(A &a, F &v)
{
    if constexpr (std::is_array_v<std::remove_const_t<F>>)
        for (auto &e : v)
            half(a, e);
    else if constexpr (kReading<A>)
    {
        uint16_t h = 0;
        a(h);
        v = scenestream::fromHalf(h);
    }
    else
        a(scenestream::toHalf(v));
}
template <class A, class F> void sixteenths(A &a, F &v)
{
    if constexpr (std::is_array_v<std::remove_const_t<F>>)
        for (auto &e : v)
            sixteenths(a, e);
    else if constexpr (kReading<A>)
    {
        int32_t q = 0;
        a(q);
        v = scenestream::fromSixteenths(q);
    }
    else
        a(scenestream::toSixteenths(v));
}

// An affine matrix (last column 0, 0, 0, 1, its translation within reach): the 3 x 3 part as halves and the translation in sixteenths,
// 30 bytes for 64; any other matrix as it is
template <class A, class S> IfIs<S, M4> io(A &a, S &s)
{
    uint8_t affine = 1;   // the layout (Shape) is the quantized one
    if constexpr (std::is_same_v<A, scenestream::Out>)
        affine = s.m[0][3] == 0.f && s.m[1][3] == 0.f && s.m[2][3] == 0.f && s.m[3][3] == 1.f && scenestream::sixteenthsFit(s.m[3][0]) &&
                         scenestream::sixteenthsFit(s.m[3][1]) && scenestream::sixteenthsFit(s.m[3][2])
                     ? 1
                     : 0;
    a(affine);
    if constexpr (kReading<A>)
        if (affine > 1)
            a.fail();
    if (!affine)
        return a(s.m);
    for (int i = 0; i < 3; ++i)
        half(a, s.m[i][0]), half(a, s.m[i][1]), half(a, s.m[i][2]);
    sixteenths(a, s.m[3][0]), sixteenths(a, s.m[3][1]), sixteenths(a, s.m[3][2]);
    if constexpr (kReading<A>)
        s.m[0][3] = s.m[1][3] = s.m[2][3] = 0.f, s.m[3][3] = 1.f;
}
template <class A, class S> IfIs<S, GameCamera> io(A &a, S &s) { a(s.ok), a(s.pos), a(s.fwd), a(s.up), a(s.fovy); }
template <class A, class S> IfIs<S, ViewCtx> io(A &a, S &s) { a(s.view), a(s.cx), a(s.cy), a(s.w), a(s.h), a(s.grid); }
template <class A, class S> IfIs<S, ParaLights> io(A &a, S &s) { a(s.dir), a(s.col); }
template <class A, class S> IfIs<S, Fog> io(A &a, S &s) { a(s.fa), a(s.maxVal), a(s.fb), a(s.col); }
template <class A, class S> IfIs<S, HudAnchor> io(A &a, S &s)
{
    a(s.x), a(s.y), sixteenths(a, s.w), a(s.view);
}
template <class A, class S> IfIs<S, Sprite> io(A &a, S &s)
{
    sixteenths(a, s.pos), half(a, s.size), half(a, s.rot), half(a, s.rgba), a(s.texId), a(s.tex0), half(a, s.uv), a(s.gsCol), a(s.aref),
        a(s.opaque), a(s.key), half(a, s.step), half(a, s.grav);
}
template <class A, class S> IfIs<S, TextQuad> io(A &a, S &s)
{
    a(s.u0), a(s.v0), a(s.u1), a(s.v1), a(s.x0), a(s.y0), a(s.x1), a(s.y1), a(s.r), a(s.g), a(s.b), a(s.a), a(s.tex0), a(s.toEdge);
}
template <class A, class S> IfIs<S, ScreenRect> io(A &a, S &s)
{
    a(s.x0), a(s.y0), a(s.x1), a(s.y1), a(s.r), a(s.g), a(s.b), a(s.a), a(s.underText), a(s.barView), a(s.tex0), a(s.u0), a(s.v0),
        a(s.u1), a(s.v1), a(s.anchor);
}
// every field but the palette, which goes once per frame in a table (several items share one block: recordItems). The object-space
// lights go only with an item that has its own (ownLight), and the point lights only up to ptN: the drawing reads no others, and the
// reader reads them after the field that says so
template <class A, class S> IfIs<S, DrawItem> io(A &a, S &s)
{
    a(s.m), a(s.node), a(s.animPkt), a(s.lodIdx), a(s.blend), half(a, s.fade), half(a, s.uvOff), half(a, s.color), half(a, s.spec),
        a(s.ownLight);
    if (s.ownLight)
        half(a, s.lightObj);
    a(s.env), half(a, s.envK), a(s.hudId), a(s.btnId), a(s.cs), a(s.aref), a(s.zmsk), a(s.lodX), a(s.ptN);
    if constexpr (std::is_same_v<A, scenestream::In>)
        if (s.ptN > 3)   // the game has three (Scene::objectPointLights)
            a.fail();
    for (int i = 0; i < std::min<int>(s.ptN, 3); ++i)
        half(a, s.ptRel[i]), half(a, s.ptCol[i]), half(a, s.ptFall[i]);
    a(s.palBlk);
}
#define WOTM_THIN_FIELDS(T, n) static_assert(sizeof(T) == (n), #T " changed: update its field list in wotm_thin.inc")
WOTM_THIN_FIELDS(GameCamera, 44);
WOTM_THIN_FIELDS(ViewCtx, 24);
WOTM_THIN_FIELDS(ParaLights, 84);
WOTM_THIN_FIELDS(Fog, 24);
WOTM_THIN_FIELDS(HudAnchor, 24);
WOTM_THIN_FIELDS(Sprite, 96);
WOTM_THIN_FIELDS(TextQuad, 56);
WOTM_THIN_FIELDS(ScreenRect, 56);
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu   // with a shared_ptr or a vector inside: the 64-bit builds (wasm32 has the same fields)
WOTM_THIN_FIELDS(DrawItem, 296);
WOTM_THIN_FIELDS(ShadowBlocker, 72);
#endif
#undef WOTM_THIN_FIELDS
}

namespace wotm_thin
{
using wotm::scenestream::In;
using wotm::scenestream::Out;
constexpr uint32_t kMagic = 0x31535457u;   // "WTS1": a recorded frame (its layout follows: layout())

using Palette = std::vector<wotm::M4>;
// the palettes of a frame's items, each once, by the block it was copied from (DrawItem::pal shares one copy per block)
struct Palettes
{
    std::vector<const Palette *> list;
    std::unordered_map<const Palette *, uint32_t> index;
    void add(const std::vector<wotm::DrawItem> &items)
    {
        for (const wotm::DrawItem &d : items)
            if (d.pal && index.emplace(d.pal.get(), static_cast<uint32_t>(list.size() + 1)).second)
                list.push_back(d.pal.get());
    }
};

static void recordItems(Out &o, const std::vector<wotm::DrawItem> &items, const Palettes &pals)
{
    o(static_cast<uint32_t>(items.size()));
    for (const wotm::DrawItem &d : items)
    {
        o(d);
        o(d.pal ? pals.index.at(d.pal.get()) : 0u);   // 0: none (the drawing reads it from RAM)
    }
}
// a count read from the bytes, refused past what they could hold (every element takes more than a byte); the elements are then read
// one by one, so a false count never makes room for itself
static bool count(In &in, uint32_t &n)
{
    in(n);
    if (n > in.left())
        in.fail();
    return in.ok();
}

static void playItems(In &in, std::vector<wotm::DrawItem> &items, const std::vector<std::shared_ptr<Palette>> &pals)
{
    items.clear();
    uint32_t n = 0;
    if (!count(in, n))
        return;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
    {
        wotm::DrawItem d;
        in(d);
        uint32_t p = 0;
        in(p);
        if (p > pals.size())
            in.fail();
        if (in.ok())
        {
            d.pal = p ? pals[p - 1] : nullptr;
            items.push_back(std::move(d));
        }
    }
}

// The layout this build's field lists write (wotm_scenestream.hpp Shape): a record carries it, and a reader of another build refuses
// the record instead of reading shifted fields. The draw item is taken with its own lights and three point lights, so its whole list counts
static uint64_t layout()
{
    static const uint64_t id = [] {
        wotm::scenestream::Shape sh;
        wotm::DrawItem d;
        d.ownLight = true, d.ptN = 3;
        sh(Palette{wotm::M4{}}), sh(static_cast<const wotm::DrawItem &>(d)), sh(wotm::Sprite{}), sh(wotm::ScreenRect{}), sh(wotm::TextQuad{}),
            sh(wotm::HudAnchor{}), sh(wotm::ParaLights{}), sh(wotm::Fog{}), sh(wotm::GameCamera{}), sh(wotm::ViewCtx{});
        return sh.id();
    }();
    return id;
}

// The frame's drawing as bytes: what the present draws from a snapshot, without the particles (they draw from a copy of the particle
// RAM), the lens flares, photo mode's lights and emitters, other views and the chase view (docs/investigacoes/2026-12-06/thin-client,
// section 3)
static std::vector<uint8_t> record(const wotm::Snapshot &s)
{
    Palettes pals;
    for (const auto *v : {&s.items, &s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        pals.add(*v);
    for (const wotm::ShadowBlocker &b : s.shadows)
        pals.add(b.casters);
    Out o;
    o(kMagic), o(layout());
    o(static_cast<uint32_t>(pals.list.size()));
    for (const Palette *p : pals.list)
        o(*p);
    for (const auto *v : {&s.items, &s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        recordItems(o, *v, pals);
    o(s.sprites);
    o(static_cast<uint32_t>(s.shadows.size()));
    for (const wotm::ShadowBlocker &b : s.shadows)
    {
        o(b.index), wotm::sixteenths(o, b.origin), wotm::half(o, b.extent), o(b.shadowCs), o(b.casterNodes);
        recordItems(o, b.casters, pals);
    }
    o(s.screenRects), o(s.screenPolys), o(s.anchors), o(s.lights), o(s.fog), o(s.cam), o(s.vctx);
    o(s.g), o(s.fields), o(s.culled), o(s.valid), o(s.paused);
    return o.take();
}

// back into a snapshot; false (and `s` not to be drawn) for bytes that are not a whole recorded frame
// false for another build's layout (`otherLayout` then true): its records are not this build's to read
static bool play(const std::vector<uint8_t> &bytes, wotm::Snapshot &s, bool *otherLayout = nullptr)
{
    In in(bytes);
    uint32_t magic = 0, n = 0;
    uint64_t shape = 0;
    in(magic), in(shape);
    if (otherLayout)
        *otherLayout = in.ok() && magic == kMagic && shape != layout();
    if (magic != kMagic || shape != layout() || !count(in, n))
        return false;
    std::vector<std::shared_ptr<Palette>> pals;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
    {
        auto p = std::make_shared<Palette>();
        in(*p);
        pals.push_back(std::move(p));
    }
    for (auto *v : {&s.items, &s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        playItems(in, *v, pals);
    in(s.sprites);
    if (!count(in, n))
        return false;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
    {
        wotm::ShadowBlocker b;
        in(b.index), wotm::sixteenths(in, b.origin), wotm::half(in, b.extent), in(b.shadowCs), in(b.casterNodes);
        playItems(in, b.casters, pals);
        s.shadows.push_back(std::move(b));
    }
    in(s.screenRects), in(s.screenPolys), in(s.anchors), in(s.lights), in(s.fog), in(s.cam), in(s.vctx);
    in(s.g), in(s.fields), in(s.culled), in(s.valid), in(s.paused);
    return in.done();
}

static bool envOn(const char *name)
{
    const char *e = std::getenv(name);
    return e && e[0] == '1';
}
// the server's copy with thin spectators: it records every frame and sends it (the server forwards the newest to each)
static bool streaming()
{
    static const bool on = envOn("WOTM_THIN_STREAM");
    return on;
}
// every captured frame is recorded, played back and drawn from what came back, and recorded again to compare: the drawing a thin
// spectator gets, checked on one machine
static bool selftest()
{
    static const bool on = envOn("WOTM_THIN_SELFTEST");
    return on;
}
// frames are captured although no window presents them (the copy is headless)
static bool recording() { return streaming() || selftest(); }

static double msSince(std::chrono::steady_clock::time_point t)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

// A captured frame on its way to the present (wotmCollectFrame): the copy sends it; the round-trip check swaps it for what came back
static void captured(wotm::Snapshot &s)
{
    if (!recording())
        return;
    static unsigned frames = 0, bad = 0;
    static double bytesSum = 0, bytesMax = 0, recordMs = 0, playMs = 0, packedSum = 0, packMs = 0;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> bytes = record(s);
    recordMs += msSince(t0);
    bytesSum += static_cast<double>(bytes.size());
    bytesMax = std::max(bytesMax, static_cast<double>(bytes.size()));
    static uint32_t sent = 0;   // the frames' own count: the game's frame counter (g_frame) starts again with every round
    if (streaming())
        wotmNetSendScene(++sent, bytes);
    if (selftest())
    {
        const auto t1 = std::chrono::steady_clock::now();
        wotm::Snapshot back;
        const bool ok = play(bytes, back);
        playMs += msSince(t1);
        if (!ok || record(back) != bytes)
            ++bad;
        else
        {
            back.hostT = s.hostT;
            back.fxCam = s.fxCam;
            s = std::move(back);
        }
        // as the server packs each frame for a thin spectator, against the one before (here the frame captured before: a spectator that
        // gets fewer frames than are captured packs each against an older one, a little bigger)
        static wotm_net::scenezip::Packer packer;
        static uint32_t packed = 0;
        std::vector<uint8_t> out;
        const auto t2 = std::chrono::steady_clock::now();
        if (packer.pack(++packed, bytes, out))
            packedSum += static_cast<double>(out.size());
        packMs += msSince(t2);
    }
    if (++frames % 300u == 0u)
    {
        std::fprintf(stderr, "[thin] %s: 300 frames recorded, %.1f KB a frame (largest %.1f), record %.2f ms%s",
                     streaming() ? "stream" : "round trip", bytesSum / 300.0 / 1024.0, bytesMax / 1024.0, recordMs / 300.0,
                     selftest() ? "" : "\n");
        if (selftest())
            std::fprintf(stderr, ", play %.2f ms, %u that did not come back the same; packed %.1f KB a frame (%.2f Mbit/s at 30 a second), "
                                 "pack %.2f ms\n",
                         playMs / 300.0, bad, packedSum / 300.0 / 1024.0, packedSum / 300.0 * 8.0 * 30.0 / 1e6, packMs / 300.0);
        bytesSum = bytesMax = recordMs = playMs = packedSum = packMs = 0;
        bad = 0;
    }
}
} // namespace wotm_thin

// WOTM_THIN=1 (MATCH thin=1): this game only draws the server copy's frames. It loads the fight's level as a spectator does, then at
// the fight's first frame boundary (wotm_overrides.cpp) stops its game here and publishes each frame that arrives, until the match ends
bool wotmThin()
{
    static const bool on = wotm_thin::envOn("WOTM_THIN");
    return on;
}

// `rdram`: the game's RAM, frozen from here but for the frame counter (g_frame), set to each drawn frame's: the runtime's watchdog reads
// it to tell a stuck game from a running one
void wotmThinWatch(uint8_t *rdram)
{
    if (!wotmNetRunning())   // the match is over (or never ran): the game goes on as a plain spectator's would
        return;
    std::fprintf(stderr, "[thin] the fight's level is loaded: drawing the server's frames from here, with no game\n");
    unsigned shown = 0, bad = 0;
    bool saidLayout = false;
    uint64_t wireAt = wotmNetSceneWireBytes(), unopenedAt = wotmNetSceneUnopened();
    double bytes = 0, playMs = 0;
    auto since = std::chrono::steady_clock::now();
    uint32_t frame = 0;
    std::vector<uint8_t> b;
    while (wotmNetRunning())
    {
        if (!wotmNetTakeScene(frame, b))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        const auto t0 = std::chrono::steady_clock::now();
        wotm::Snapshot s;
        bool otherLayout = false;
        if (!wotm_thin::play(b, s, &otherLayout))
        {
            ++bad;
            if (otherLayout && !saidLayout)
                std::fprintf(stderr, "[thin] the server's frames are in another build's layout: nothing to draw (reload the page)\n");
            saidLayout = saidLayout || otherLayout;
            continue;
        }
        wotm::guestmem::put(rdram, wotm::sym::g_frame, s.g);
        playMs += wotm_thin::msSince(t0);
        bytes += static_cast<double>(b.size());
        s.hostT = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();   // as wotm_live::hostNow
        {
            wotm_live::Capture &c = wotm_live::capture();
            std::lock_guard<std::mutex> lk(c.m);
            c.publish(std::move(s));
        }
        if (++shown % 300u == 0u)
        {
            const double secs = wotm_thin::msSince(since) / 1000.0;
            const uint64_t wire = wotmNetSceneWireBytes(), unopened = wotmNetSceneUnopened();
            const double wireKbit = wire >= wireAt ? static_cast<double>(wire - wireAt) * 8.0 / 1000.0 / secs : 0.0;
            std::fprintf(stderr, "[thin] frame %u: 300 frames drawn in %.1f s (%.1f a second), %.0f kbit/s on the wire (%.0f opened), play %.2f ms, "
                                 "%u refused, %llu that did not open\n",
                         frame, secs, 300.0 / secs, wireKbit, bytes * 8.0 / 1000.0 / secs, playMs / 300.0, bad,
                         static_cast<unsigned long long>(unopened >= unopenedAt ? unopened - unopenedAt : 0u));
            wireAt = wire, unopenedAt = unopened;
            since = std::chrono::steady_clock::now();
            bytes = playMs = 0;
            bad = 0;
        }
    }
    std::fprintf(stderr, "[thin] the match ended after %u frame(s) drawn\n", shown);
}
