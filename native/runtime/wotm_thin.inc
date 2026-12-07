// ABOUTME: Thin spectators (docs/investigacoes/2026-12-06/thin-client): the captured frame's drawing recorded as bytes and played back,
// ABOUTME: the server's copy sending it (WOTM_THIN_STREAM), a spectator drawing it with no game (WOTM_THIN), a round-trip check (WOTM_THIN_SELFTEST).
#include "wotm_scenestream.hpp"
#include "wotm_soundstream.hpp"   // what the copy's game has playing (wotm_snd.inc: wotmSoundLive, wotmSoundFollow)
#include "wotm_net_scenezip.hpp"   // the round trip measures the frames packed as the server packs them for a thin spectator

// the match connection (wotm_overrides.cpp, wotm_sync::g_net): the copy's drawing out, a thin spectator's in
void wotmNetSendScene(uint32_t frame, const std::vector<uint8_t> &bytes, uint8_t seat);   // a frame drawn for that seat's view
uint8_t wotmNetSceneSeats();             // the copy: the seats thin spectators follow (bit n: seat n), as the server says
bool wotmThinSample();                   // wotm_overrides.cpp: a thin player's pad sample for the next sealed frame, when due
void wotmNetSendSceneSeat(uint8_t seat);   // a thin spectator: the seat it follows
bool wotmNetTakeScene(uint32_t &frame, std::vector<uint8_t> &bytes, uint8_t &seat);   // and the seat it is drawn for
bool wotmNetRunning();
uint64_t wotmNetSceneWireBytes();      // a thin spectator's frames of drawing as they came, packed (MatchClient::sceneStats)
uint64_t wotmNetSceneUnopened();       // and whole frames that did not open
namespace wotm_live   // wotm_framecapture.inc: the game text the font hooks sent last, and a thin spectator's in its place
{
static bool liveText(std::vector<wotm::TextQuad> &out);
static void setLiveText(std::vector<wotm::TextQuad> text);
static void viewText(int view, std::vector<wotm::TextQuad> &out);
}

namespace wotm
{
// The field list of each struct the drawing reads (wotm_scenestream.hpp): the writer and the reader go through the same list. A field
// added to one of these structs must be added here, or a thin spectator draws without it (the sizes below stop the build until then)
template <class S, class T> using IfIs = std::enable_if_t<std::is_same_v<std::remove_const_t<S>, T>>;
using scenestream::half;
using scenestream::sixteenths;

// an affine matrix in halves and sixteenths, any other whole (scenestream::matrix)
template <class A, class S> IfIs<S, M4> io(A &a, S &s) { scenestream::matrix(a, s.m); }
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
// every field but the matrix and the palette (recordItems: the matrix quantized or whole by list, the palette once per frame in a table,
// since several items share one block). The object-space lights go only with an item that has its own (ownLight), and the point lights
// only up to ptN: the drawing reads no others, and the reader reads them after the field that says so. The fade stays whole (just under
// 1 is the translucent pass), and so does the UV offset (an animation channel's value, not wrapped: a half loses its phase)
template <class A, class S> IfIs<S, DrawItem> io(A &a, S &s)
{
    a(s.node), a(s.animPkt), a(s.lodIdx), a(s.blend), a(s.fade), a(s.uvOff), half(a, s.color), half(a, s.spec), a(s.ownLight);
    if (s.ownLight)
        half(a, s.lightObj);
    a(s.env), half(a, s.envK), a(s.hudId), a(s.btnId), a(s.cs), a(s.aref), a(s.zmsk), a(s.lodX), a(s.ptN);
    if constexpr (scenestream::kReading<A>)
        if (s.ptN > 3)   // the game has three (Scene::objectPointLights)
            a.fail();
    for (int i = 0; i < std::min<int>(s.ptN, 3); ++i)
        half(a, s.ptRel[i]), half(a, s.ptCol[i]), half(a, s.ptFall[i]);
    a(s.palBlk);
}
template <class A, class S> IfIs<S, FxSystem> io(A &a, S &s) { a(s.base), a(s.index), a(s.type), a(s.n), a(s.key); }
// A float's bits as they are (a particle's w: a sprite's bits in a position, the color position in a velocity)
template <class A> void bits(A &a, float &v)
{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof u);
    a(u);
    if constexpr (scenestream::kReading<A>)
        std::memcpy(&v, &u, sizeof u);
}
// A particle's position (x, y, z in sixteenths) and velocity (x, y, z as halves), their w as it is
template <class A> void particlePos(A &a, float (&v)[4]) { sixteenths(a, v[0]), sixteenths(a, v[1]), sixteenths(a, v[2]), bits(a, v[3]); }
template <class A> void particleVel(A &a, float (&v)[4]) { half(a, v[0]), half(a, v[1]), half(a, v[2]), bits(a, v[3]); }
// a shadow's own fields (its casters follow as a list of items)
template <class A, class S> IfIs<S, ShadowBlocker> io(A &a, S &s)
{
    a(s.index), sixteenths(a, s.origin), half(a, s.extent), a(s.shadowCs), a(s.casterNodes);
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
WOTM_THIN_FIELDS(FxSystem, 20);
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu   // with a shared_ptr or a vector inside: the 64-bit builds (wasm32 has the same fields)
WOTM_THIN_FIELDS(DrawItem, 296);
WOTM_THIN_FIELDS(ShadowBlocker, 72);
#endif
#undef WOTM_THIN_FIELDS
}

namespace wotm_thin
{
// Seats thin spectators follow (bit n: seat n), as the copy draws them: the server says which (wotmNetSceneSeats), or WOTM_THIN_SEATS in
// the round trip. Seat 0 is the copy's own view, always drawn; seats 1 to 3 are its game views 1 to 3, whose HUD the capture keeps apart
// for them (seatHud: wotm_framecapture.inc; only in a game with a local view, as the copy is)
static uint8_t g_seats = 0;
inline bool seatHud(int view) { return view >= 1 && view < 4 && ((g_seats >> view) & 1u) && wotm_live::localView() >= 0; }
// Seats 5 to 8 (k 0 to 3) have no game view: a followed one's frame is the chase camera's, which the capture draws for it into g_chase
inline bool chaseWanted(int k) { return k >= 0 && k < 4 && ((g_seats >> (4 + k)) & 1u); }
static std::shared_ptr<wotm::Snapshot> g_chase[4];
static double g_chaseMs = 0;   // the capture's time drawing them (the round trip's report), and how many
static unsigned g_chaseFrames = 0;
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

// A list's items, the matrices quantized (wotm::io(M4)) or `whole`: the lists the game places in front of the camera every frame (sky,
// buttons, HUD: eye + R * offset) keep theirs whole, as the camera goes, or they would swim against it by up to 1/32 of a unit
static void recordItems(Out &o, const std::vector<wotm::DrawItem> &items, const Palettes &pals, bool whole)
{
    o(static_cast<uint32_t>(items.size()));
    for (const wotm::DrawItem &d : items)
    {
        whole ? o(d.m.m) : o(d.m);
        o(d);
        o(d.pal ? pals.index.at(d.pal.get()) : 0u);   // 0: none (the drawing reads it from RAM)
    }
}
// the world's items (and the shadows' casters) quantized, the camera's whole
static constexpr bool kWorld = false, kWhole = true;
// A particle RAM range: where, how long, what it holds, then its bytes: positions and velocities quantized a vector at a time (a range of
// them not in whole vectors goes as it is), anything else as it is
static void recordRange(Out &o, const uint8_t *fxRam, uint32_t at, uint32_t n, wotm::FxBytes holds)
{
    if (n % 16u)
        holds = wotm::FxBytes::raw;
    o(at), o(n), o(static_cast<uint8_t>(holds));
    if (holds == wotm::FxBytes::raw)
        return o.bytes(fxRam + at, n);
    for (uint32_t i = 0; i < n; i += 16u)
    {
        float v[4];
        std::memcpy(v, fxRam + at + i, sizeof v);
        holds == wotm::FxBytes::positions ? wotm::particlePos(o, v) : wotm::particleVel(o, v);
    }
}
static void playRange(In &in, uint8_t *fxRam, uint32_t fxRamSize)
{
    uint32_t at = 0, n = 0;
    uint8_t holds = 0;
    in(at), in(n), in(holds);
    if (at < 0x1000 || at > fxRamSize || n > fxRamSize - at || holds > static_cast<uint8_t>(wotm::FxBytes::velocities) ||
        (holds != 0 && n % 16u))
        return in.fail();
    if (holds == 0)
        return in.bytes(fxRam + at, n);
    for (uint32_t i = 0; i < n && in.ok(); i += 16u)
    {
        float v[4];
        holds == static_cast<uint8_t>(wotm::FxBytes::positions) ? wotm::particlePos(in, v) : wotm::particleVel(in, v);
        if (in.ok())
            std::memcpy(fxRam + at + i, v, sizeof v);
    }
}

// A thin spectator's copy of the particle RAM (the round trip's too): played frames write what their particles' drawing reads into it
static uint8_t *particleRam()
{
    static const std::unique_ptr<uint8_t[]> ram(new uint8_t[PS2_RAM_SIZE]());
    return ram.get();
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

static void playItems(In &in, std::vector<wotm::DrawItem> &items, const std::vector<std::shared_ptr<Palette>> &pals, bool whole)
{
    items.clear();
    uint32_t n = 0;
    if (!count(in, n))
        return;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
    {
        wotm::DrawItem d;
        whole ? in(d.m.m) : in(d.m);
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

// The layout this build's records have (wotm_scenestream.hpp Shape): every part in the order record writes it, each with its field list,
// so a part added, moved or changed changes it; a reader of another build refuses the record instead of reading shifted fields. The
// draw item is taken with its own lights and three point lights, so its whole list counts
static uint64_t layout()
{
    static const uint64_t id = [] {
        wotm::scenestream::Shape sh;
        const wotm::Snapshot s{};
        const wotm::M4 m{};
        wotm::DrawItem d;
        d.ownLight = true, d.ptN = 3;
        float v[4] = {};
        sh(Palette{m});   // the palettes
        sh(uint32_t{}), sh(m), sh(m.m), sh(static_cast<const wotm::DrawItem &>(d)), sh(uint32_t{});   // a list of items (recordItems)
        sh(s.sprites), sh(uint32_t{}), sh(wotm::ShadowBlocker{});   // sprites, shadows
        sh(s.screenRects), sh(s.screenPolys), sh(std::vector<wotm::TextQuad>{});   // bars and fades, HUD polygons, text
        sh(s.fx), sh(uint32_t{}), sh(uint32_t{}), sh(uint32_t{}), sh(uint8_t{}), wotm::particlePos(sh, v), wotm::particleVel(sh, v), sh(s.fxCam);   // particles
        sh(wotm::soundstream::State{});   // sounds
        sh(s.anchors), sh(s.lights), sh(s.fog), sh(s.cam), sh(s.vctx), sh(s.g), sh(s.fields), sh(s.culled), sh(s.valid), sh(s.paused);
        return sh.id();
    }();
    return id;
}

// Where a recorded frame's bytes go (the round trip's report): where each part ends in the bytes (the palettes with the header before
// them), and how many things it holds
struct Sections
{
    enum Part { kPalettes, kItems, kSprites, kShadows, kRects, kPolys, kText, kParticles, kSound, kRest, kParts };
    size_t end[kParts] = {}, count[kParts] = {};
};

// What a thin frame carries besides the snapshot: the game text the font hooks sent last and what the game has playing
struct TextAndSound
{
    std::vector<wotm::TextQuad> text;
    wotm::soundstream::State sound;
};

// The frame's drawing as bytes: what the present draws from a snapshot, its text and sound (`more`) and the particles (the systems the
// view draws and what their drawing reads of the particle RAM: Particles::forEachRange, from the frame's shadow copy), without the lens
// flares, photo mode's lights and emitters, other views and the chase view (docs/investigacoes/2026-12-06/thin-client, section 3)
// `view`: the local view whose enemy bars go (the copy's; -1 = all)
static std::vector<uint8_t> record(const wotm::Snapshot &s, const TextAndSound &more, int view, Sections *sections = nullptr)
{
    Palettes pals;
    for (const auto *v : {&s.items, &s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        pals.add(*v);
    for (const wotm::ShadowBlocker &b : s.shadows)
        pals.add(b.casters);
    Out o;
    auto mark = [&](Sections::Part part, size_t n) {   // `part` ends here
        if (sections)
            sections->end[part] = o.size(), sections->count[part] = n;
    };
    size_t items = 0;
    for (const auto *v : {&s.items, &s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        items += v->size();
    o(kMagic), o(layout());
    o(static_cast<uint32_t>(pals.list.size()));
    for (const Palette *p : pals.list)
        o(*p);
    mark(Sections::kPalettes, pals.list.size());
    recordItems(o, s.items, pals, kWorld);
    for (const auto *v : {&s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        recordItems(o, *v, pals, kWhole);
    mark(Sections::kItems, items);
    o(s.sprites);
    mark(Sections::kSprites, s.sprites.size());
    o(static_cast<uint32_t>(s.shadows.size()));
    for (const wotm::ShadowBlocker &b : s.shadows)
    {
        o(b);
        recordItems(o, b.casters, pals, kWorld);
    }
    mark(Sections::kShadows, s.shadows.size());
    // the fades, and the enemy bars of the copy's own view: its game builds bars for each of its views, and a thin spectator draws
    // one (in a frame of a shared view, as the present picks them)
    // (a chase seat's HUD block, bars 4 to 7, only in that seat's own frame)
    auto drawn = [&](const wotm::ScreenRect &r) {
        return r.barView < 0 || r.barView == view || (r.barView < 4 && (view < 0 || !s.vctx.shared()));
    };
    const auto rects = static_cast<uint32_t>(std::count_if(s.screenRects.begin(), s.screenRects.end(), drawn));
    o(rects);
    for (const wotm::ScreenRect &r : s.screenRects)
        if (drawn(r))
            o(r);
    mark(Sections::kRects, rects);
    o(s.screenPolys);
    mark(Sections::kPolys, s.screenPolys.size());
    o(more.text);
    mark(Sections::kText, more.text.size());
    static const std::vector<wotm::FxSystem> kNone;
    // no shadow copy (WOTM_FXLIVE): no particles; and no systems in this view, no RAM (the copy's other views can have some)
    const std::vector<wotm::FxSystem> &fx = s.fxRam && !s.fx.empty() ? s.fx : kNone;
    const wotm::Ram fxRam{s.fxRam.get(), s.fxRamSize};
    uint32_t ranges = 0;
    size_t particles = 0;
    if (!fx.empty())
        wotm::Particles::forEachRange(fxRam, fx, false, [&](uint32_t, uint32_t, wotm::FxBytes) { ++ranges; });
    o(fx), o(ranges);
    if (!fx.empty())
        wotm::Particles::forEachRange(fxRam, fx, false, [&](uint32_t at, uint32_t n, wotm::FxBytes holds) { recordRange(o, fxRam.p, at, n, holds); });
    for (const wotm::FxSystem &f : fx)
        particles += static_cast<size_t>(std::max(f.n, 0));
    o(s.fxCam);   // the camera the particle RAM was built with, when it is not the frame's (a chase view)
    mark(Sections::kParticles, particles);
    o(more.sound);
    mark(Sections::kSound, more.sound.live.size());
    o(s.anchors), o(s.lights), o(s.fog), o(s.cam), o(s.vctx);
    o(s.g), o(s.fields), o(s.culled), o(s.valid), o(s.paused);
    mark(Sections::kRest, 0);
    return o.take();
}

// Seat `seat`'s frame: 1 to 3, the copy's game view of that number, with its HUD (the capture keeps it for a followed seat); 4 to 7, the
// chase camera's scene (g_chase, moved out when nothing else holds it), with its particles turned to it (fxCam) and, in a frame whose
// view is whole (a grapple, the victory pose), the frame-wide fades, as a player of that seat sees them. And the frame's enemy bars of
// that seat, its anchors and particle RAM
static bool seatSnapshot(const wotm::Snapshot &s, int seat, wotm::Snapshot &out)
{
    if (seat >= 1 && seat <= 3)
    {
        const std::shared_ptr<wotm::Snapshot> &view = s.views[static_cast<size_t>(seat - 1)];
        if (!view)
            return false;
        out = *view;
    }
    else if (seat >= 4 && seat <= 7)
    {
        std::shared_ptr<wotm::Snapshot> &chase = g_chase[seat - 4];
        if (!chase)
            return false;
        if (chase.use_count() == 1)
            out = std::move(*chase);
        else
            out = *chase;
        if (!s.vctx.shared())
            for (const wotm::ScreenRect &r : s.screenRects)
                if (r.barView < 0)
                    out.screenRects.push_back(r);
    }
    else
        return false;
    for (const wotm::ScreenRect &r : s.screenRects)
        if (r.barView == seat)
            out.screenRects.push_back(r);
    out.anchors = s.anchors;
    out.fxRam = s.fxRam, out.fxRamSize = s.fxRamSize;
    out.fields = s.fields, out.paused = s.paused, out.hostT = s.hostT;
    return true;
}

// back into a snapshot; false (and `s` not to be drawn) for bytes that are not a whole recorded frame
// false for another build's layout (`otherLayout` then true): its records are not this build's to read
static bool play(const std::vector<uint8_t> &bytes, wotm::Snapshot &s, TextAndSound &more, bool *otherLayout = nullptr)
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
    playItems(in, s.items, pals, kWorld);
    for (auto *v : {&s.sky, &s.overlay, &s.hud, &s.hp, &s.hpOverlay})
        playItems(in, *v, pals, kWhole);
    in(s.sprites);
    if (!count(in, n))
        return false;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
    {
        wotm::ShadowBlocker b;
        in(b);
        playItems(in, b.casters, pals, kWorld);
        s.shadows.push_back(std::move(b));
    }
    in(s.screenRects), in(s.screenPolys), in(more.text);
    // the particle RAM ranges go into this spectator's own copy of the RAM (never the game's), and its drawing reads a shadow copy of it
    in(s.fx);
    for (const wotm::FxSystem &f : s.fx)   // a system of fx[], with no more particles than the capture keeps
        if (f.index >= wotm::fxaddr::count || f.base != wotm::fxaddr::fx + f.index * wotm::fxaddr::stride || f.n < 0 || f.n > 1024)
            in.fail();
    if (!count(in, n))
        return false;
    uint8_t *fxRam = particleRam();
    for (uint32_t i = 0; i < n && in.ok(); ++i)
        playRange(in, fxRam, PS2_RAM_SIZE);
    in(s.fxCam);
    in(more.sound);
    in(s.anchors), in(s.lights), in(s.fog), in(s.cam), in(s.vctx);
    in(s.g), in(s.fields), in(s.culled), in(s.valid), in(s.paused);
    if (!in.done())
        return false;
    // shadowRam writes the views' previous matrices over their range: the copy's, which came in it. Without a shadow copy (all of them
    // still held) no particles: the drawing would read the game's RAM, stopped at the fight's first frame
    if (!s.fx.empty())
        s.fxRam = wotm::Particles::shadowRam(wotm::Ram{fxRam, PS2_RAM_SIZE}, s.fx,
                                             reinterpret_cast<const float *>(fxRam + wotm::fxaddr::viewPrevMat));
    if (!s.fxRam)
        s.fx.clear();
    s.fxRamSize = s.fxRam ? PS2_RAM_SIZE : 0;
    s.fxDust = s.fxRam != nullptr;   // the dust texture's inputs came in the ranges
    return true;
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
// a followed chase seat drawn by the capture in `ms` (the round trip's report)
static void chaseDrawn(double ms) { g_chaseMs += ms, ++g_chaseFrames; }

// A captured frame on its way to the present (wotmCollectFrame): the copy sends it; the round-trip check swaps it for what came back
static void captured(wotm::Snapshot &s)
{
    if (!recording())
        return;
    static unsigned frames = 0, bad = 0;
    static double bytesSum = 0, bytesMax = 0, recordMs = 0, playMs = 0, packedSum = 0, packMs = 0;
    static double partRaw[Sections::kParts] = {}, partPacked[Sections::kParts] = {}, partCount[Sections::kParts] = {};
    Sections sections;
    const auto t0 = std::chrono::steady_clock::now();
    TextAndSound more;
    wotm_live::liveText(more.text);
    more.sound = wotmSoundLive();
    const int view = wotm_live::localView();   // once: a spectator's keys can change it meanwhile
    std::vector<uint8_t> bytes = record(s, more, view, &sections);
    recordMs += msSince(t0);
    bytesSum += static_cast<double>(bytes.size());
    bytesMax = std::max(bytesMax, static_cast<double>(bytes.size()));
    static uint32_t sent = 0;   // the frames' own count: the game's frame counter (g_frame) starts again with every round
    ++sent;
    if (streaming())
        wotmNetSendScene(sent, bytes, 0);
    // the other seats thin spectators follow, each from its view (the round trip times them: WOTM_THIN_SEATS)
    static const uint8_t testSeats = [] { const char *e = std::getenv("WOTM_THIN_SEATS"); return static_cast<uint8_t>(e ? std::strtoul(e, nullptr, 0) : 0u); }();
    const uint8_t seatsWanted = streaming() ? wotmNetSceneSeats() : testSeats;
    static double seatMs = 0, seatBytes = 0;
    static unsigned seatFrames = 0;
    for (int seat = 1; seat < 8; ++seat)
    {
        wotm::Snapshot seatSnap;
        // a seat followed since the frame before: its HUD is kept from now (g_seats), so its first frame is the next one
        if (!(((seatsWanted & g_seats) >> seat) & 1u) || !seatSnapshot(s, seat, seatSnap))
            continue;
        const auto ts = std::chrono::steady_clock::now();
        TextAndSound seatMore;
        if (seat >= 4 && !s.vctx.shared())   // a chase seat in a whole view: the frame's text (seats 5 to 8 have none of their own)
            seatMore.text = more.text;
        else
            wotm_live::viewText(seat, seatMore.text);
        seatMore.sound = more.sound;   // the copy's mix, one listener
        const std::vector<uint8_t> seatBytes1 = record(seatSnap, seatMore, seat);
        seatMs += msSince(ts), seatBytes += static_cast<double>(seatBytes1.size()), ++seatFrames;
        if (streaming())
            wotmNetSendScene(sent, seatBytes1, static_cast<uint8_t>(seat));
    }
    for (auto &ch : g_chase)
        ch.reset();
    g_seats = seatsWanted;   // the hooks keep these views' HUD, and the capture draws these chase views, from the next frame
    if (selftest())
    {
        const auto t1 = std::chrono::steady_clock::now();
        wotm::Snapshot back;
        TextAndSound backMore;
        const bool ok = play(bytes, back, backMore);
        playMs += msSince(t1);
        if (!ok || record(back, backMore, view) != bytes)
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
        // each part packed alone against its own the frame before
        static wotm_net::scenezip::Packer partPackers[Sections::kParts];
        for (int p = 0; p < Sections::kParts; ++p)
        {
            const size_t begin = p ? sections.end[p - 1] : 0u;
            const std::vector<uint8_t> part(bytes.begin() + static_cast<ptrdiff_t>(begin), bytes.begin() + static_cast<ptrdiff_t>(sections.end[p]));
            partRaw[p] += static_cast<double>(part.size());
            partCount[p] += static_cast<double>(sections.count[p]);
            if (partPackers[p].pack(packed, part, out))
                partPacked[p] += static_cast<double>(out.size());
        }
    }
    if (++frames % 300u == 0u)
    {
        std::fprintf(stderr, "[thin] %s: 300 frames recorded, %.1f KB a frame (largest %.1f), record %.2f ms%s",
                     streaming() ? "stream" : "round trip", bytesSum / 300.0 / 1024.0, bytesMax / 1024.0, recordMs / 300.0,
                     selftest() ? "" : "\n");
        if (selftest())
        {
            std::fprintf(stderr, ", play %.2f ms, %u that did not come back the same; packed %.1f KB a frame (%.2f Mbit/s at 30 a second), "
                                 "pack %.2f ms\n",
                         playMs / 300.0, bad, packedSum / 300.0 / 1024.0, packedSum / 300.0 * 8.0 * 30.0 / 1e6, packMs / 300.0);
            static const char *const kNames[Sections::kParts] = {"palettes",       "draw items",   "sprites", "shadows",
                                                                 "bars and fades", "HUD polygons", "text",    "particles",
                                                                 "sounds",         "the rest"};
            std::string line;
            char part[96];
            for (int p = 0; p < Sections::kParts; ++p)
            {
                std::snprintf(part, sizeof part, "%s%s %.1f/%.1f (%.0f)", p ? ", " : "", kNames[p], partRaw[p] / 300.0 / 1024.0,
                              partPacked[p] / 300.0 / 1024.0, partCount[p] / 300.0);
                line += part;
                partRaw[p] = partPacked[p] = partCount[p] = 0;
            }
            std::fprintf(stderr, "[thin] where a frame's bytes go, raw/packed KB (things): %s\n", line.c_str());
        }
        if (seatFrames)   // the other seats followed, each drawn from its view; a chase view's collection on top
            std::fprintf(stderr, "[thin] other seats: %u frames drawn, %.2f ms and %.1f KB each; %u chase views collected, %.2f ms each\n",
                         seatFrames, seatMs / seatFrames, seatBytes / seatFrames / 1024.0, g_chaseFrames,
                         g_chaseFrames ? g_chaseMs / g_chaseFrames : 0.0);
        seatMs = seatBytes = 0, seatFrames = 0;
        g_chaseMs = 0, g_chaseFrames = 0;
        bytesSum = bytesMax = recordMs = playMs = packedSum = packMs = 0;
        bad = 0;
    }
}
} // namespace wotm_thin

// WOTM_THIN=1 (MATCH thin=1): this game only draws the server copy's frames. It loads the fight's level as a spectator does, then at
// the fight's first frame boundary (wotm_overrides.cpp) stops its game here and publishes each frame that arrives, until the match ends
// the seats a thin spectator follows on this copy (wotm_overrides.cpp: the chase HUD of seats 5 to 8)
uint8_t wotmThinSeats() { return wotm_thin::g_seats; }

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
    wotmSoundStopAll();   // its own game's: from here it plays the copy's (wotmSoundFollow)
    unsigned shown = 0, bad = 0;
    size_t sounds = 0;   // the copy's sounds this engine plays
    bool saidLayout = false;
    uint64_t wireAt = wotmNetSceneWireBytes(), unopenedAt = wotmNetSceneUnopened();
    double bytes = 0, playMs = 0;
    auto since = std::chrono::steady_clock::now();
    uint32_t frame = 0;
    std::vector<uint8_t> b;
    // The sound engine runs on time, frames or not (a locked engine is stepped by the game's frames, and this game has none): 60 fields a
    // second, at most 12 at a time after a stall
    auto soundAt = std::chrono::steady_clock::now();
    double fieldsDue = 0;
    int seat = -1;   // the seat this spectator follows, as the server was last told
    uint8_t drawnSeat = 0;   // and the seat of the newest frame drawn (seat 1's while the copy has not drawn that one)
    while (wotmNetRunning())
    {
        if (const int follow = std::clamp(wotm_live::localView(), 0, 7); follow != seat)   // its keys (wotm_live::watchKeys): 1-8 a seat, 0 all
            wotmNetSendSceneSeat(static_cast<uint8_t>(seat = follow));
        while (wotmThinSample())   // a thin player: its samples, one per frame the server seals (docs/ONLINE.md "Thin players")
        {
        }
        fieldsDue = std::min(fieldsDue + wotm_thin::msSince(soundAt) * 0.06, 12.0);
        soundAt = std::chrono::steady_clock::now();
        if (fieldsDue >= 1.0)
        {
            const unsigned fields = static_cast<unsigned>(fieldsDue);
            wotmSoundFrame(fields, true);
            fieldsDue -= fields;
        }
        if (!wotmNetTakeScene(frame, b, drawnSeat))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        const auto t0 = std::chrono::steady_clock::now();
        wotm::Snapshot s;
        wotm_thin::TextAndSound more;
        bool otherLayout = false;
        if (!wotm_thin::play(b, s, more, &otherLayout))
        {
            ++bad;
            if (otherLayout && !saidLayout)
                std::fprintf(stderr, "[thin] the server's frames are in another build's layout: nothing to draw (reload the page)\n");
            saidLayout = saidLayout || otherLayout;
            continue;
        }
        wotm::guestmem::put(rdram, wotm::sym::g_frame, s.g);
        wotm_live::setLiveText(std::move(more.text));
        sounds = wotmSoundFollow(more.sound);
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
                                 "%u refused, %llu that did not open, %zu of the copy's sounds playing, seat %d's view\n",
                         frame, secs, 300.0 / secs, wireKbit, bytes * 8.0 / 1000.0 / secs, playMs / 300.0, bad,
                         static_cast<unsigned long long>(unopened >= unopenedAt ? unopened - unopenedAt : 0u), sounds, drawnSeat + 1);
            wireAt = wire, unopenedAt = unopened;
            since = std::chrono::steady_clock::now();
            bytes = playMs = 0;
            bad = 0;
        }
    }
    std::fprintf(stderr, "[thin] the match ended after %u frame(s) drawn\n", shown);
}
