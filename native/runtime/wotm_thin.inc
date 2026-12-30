// ABOUTME: Thin spectators (docs/investigacoes/2026-12-06/thin-client): the captured frame's drawing recorded as bytes and played back,
// ABOUTME: the server's copy sending it (WOTM_THIN_STREAM), a spectator drawing it with no game (WOTM_THIN), a round-trip check (WOTM_THIN_SELFTEST).
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include "wotm_scenestream.hpp"
#include "wotm_soundstream.hpp"   // what the copy's game has playing (wotm_snd.inc: wotmSoundLive, wotmSoundFollow)
#include "wotm_net_scenezip.hpp"   // the round trip measures the frames packed as the server packs them for a thin spectator
#include "wotm_promote.hpp"        // ThinMode: thinActive vs streamFirstHidden predicates
#include "wotm_aoi.hpp"   // each seat's frame cut to its area of interest (WOTM_THIN_AOI)
#include "wotm_ordered_worker.hpp"   // the copy's recording thread (Recorder)
#include "wotm_orbitahead.hpp"   // a thin player's local camera: the copy's orbit report, and the turn of its samples
#include "wotm_mouse.hpp"   // and the mouse that turns it (the window captures the cursor while asked)

// the match connection (wotm_overrides.cpp, wotm_sync::g_net): the copy's drawing out, a thin spectator's in
void wotmNetSendScene(uint32_t frame, const std::vector<uint8_t> &bytes, uint8_t seat);   // a frame drawn for that seat's view
uint32_t wotmNetSceneSeats();            // the copy: the seats thin spectators follow (bit n: seat n), as the server says
void wotmThinFinish();                   // below: the recording thread sends what it holds and ends
bool wotmThinSample();                   // wotm_overrides.cpp: a thin player's pad sample for the next sealed frame, when due
namespace wotm_levelpatch   // wotm_levelpatch.inc (wotm_overrides.cpp): the last stage load's signature (wotm_levelsig.hpp)
{
uint64_t levelSignature();
}
// the copy: camera `view`'s orbit this frame and the player it follows (wotm_orbit.inc report); false when the orbit is off
bool wotmOrbitReport(int view, int &slot, wotm::orbitturn::Report &r);
// a thin player: the turn of its samples the copy had not run, and the frame of the last one (false: no seat of its own, or not `seat`)
bool wotmThinAhead(int seat, const wotm::orbitturn::Report &r, wotm::orbitturn::Ahead &a, uint32_t &through);
uint16_t wotmThinPresses();   // and the buttons it pressed since this was asked last (bits set)
// and the copy's turn between two of its frames of that seat, by the sealed inputs it ran (false: not all sealed here yet)
bool wotmThinBetween(int seat, const wotm::orbitturn::Report &r1, const wotm::orbitturn::Report &r2, wotm::orbitturn::Ahead &a);
void wotmThinForget();   // a thin player's match starts: no sample or press of an earlier one
bool wotmThinPlaying();  // a thin client that holds a seat (not a spectator)
namespace wotm_photo   // wotm_photo.inc: the HUD made for the copy's camera follows a thin player's turned one
{
static void followThinCamera(wotm::Snapshot &s, const wotm::GameCamera &from);
}
void wotmNetSendSceneSeat(uint8_t seat);   // a thin spectator: the seat it follows
bool wotmNetTakeScene(uint32_t &frame, std::vector<uint8_t> &bytes, uint8_t &seat);   // and the seat it is drawn for
bool wotmNetRunning();
uint64_t wotmNetSceneWireBytes();      // a thin spectator's frames of drawing as they came, packed (MatchClient::sceneStats)
uint64_t wotmNetSceneUnopened();       // and whole frames that did not open
uint64_t wotmNetSceneFrames();         // and whole frames received and unpacked
void wotmRequestStop();                // wotm_overrides.cpp: the game stops (as the window's close button does)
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
using scenestream::halfOr;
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
// only up to ptN: the drawing reads no others, and the reader reads them after the field that says so; their position and falloff go
// whole when a half cannot hold them (halfOr). The fade stays whole (just under 1 is the translucent pass), and so does the UV offset (an
// animation channel's value, not wrapped: a half loses its phase)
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
        halfOr(a, s.ptRel[i]), half(a, s.ptCol[i]), halfOr(a, s.ptFall[i]);
    a(s.palBlk);
}
template <class A, class S> IfIs<S, FxSystem> io(A &a, S &s) { a(s.base), a(s.index), a(s.type), a(s.n), a(s.key), a(s.tint); }
namespace orbitturn
{
template <class A, class S> IfIs<S, Report> io(A &a, S &s)
{
    a(s.on), a(s.stickFrame), a(s.mouseFrame), a(s.pivot), a(s.elev), a(s.base), a(s.az), a(s.epoch);
}
}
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
WOTM_THIN_FIELDS(FxSystem, 24);
WOTM_THIN_FIELDS(orbitturn::Report, 40);
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu   // with a shared_ptr or a vector inside: the 64-bit builds (wasm32 has the same fields)
WOTM_THIN_FIELDS(DrawItem, 296);
WOTM_THIN_FIELDS(ShadowBlocker, 72);
#endif
#undef WOTM_THIN_FIELDS
}

namespace wotm_thin
{
// Seats thin spectators follow (bit n: seat n), as the copy draws them: the server says which (wotmNetSceneSeats), or WOTM_THIN_SEATS in
// the round trip. Seat 0 is the copy's own view, always drawn; the other seats of the game's players are its game views 1 to 3, whose HUD
// the capture keeps apart for them (seatHud: wotm_framecapture.inc; only in a game with a local view, as the copy is). A seat's view is
// its game slot (wotm::seats::slotOfSeat)
static uint32_t g_seats = 0;
inline bool seatHud(int view)
{
    const int seat = wotm::seats::seatOfSlot(view, wotm::seats::envGamePlayers());
    return view >= 1 && view < 4 && seat >= 0 && ((g_seats >> seat) & 1u) && wotm_live::localView() >= 0;
}
// The pad seats (AI k 0 to 25, the game's slot 4 + k) have no game view: a followed one's frame is the chase camera's, which the capture
// draws for it into g_chase
inline bool chaseWanted(int k)
{
    return k >= 0 && k < wotm::chasecam::kSeats && ((g_seats >> wotm::seats::seatOfSlot(4 + k, wotm::seats::envGamePlayers())) & 1u);
}
static std::shared_ptr<wotm::Snapshot> g_chase[wotm::chasecam::kSeats];
static double g_chaseMs = 0;   // the capture's time drawing them (the round trip's report), and how many
static unsigned g_chaseFrames = 0;
using wotm::scenestream::In;
using wotm::scenestream::Out;
constexpr uint32_t kMagic = 0x31535457u;   // "WTS1": a recorded frame (its layout follows: layout())

static bool envOn(const char *name);
// the copy records its palettes' bones as turns where they are (scenestream::bone): a layout of its own, which every reader takes
static bool bonePalettes()
{
    static const bool on = envOn("WOTM_THIN_QPALETTE");
    return on;
}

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
// a range read back, its bytes as they go into the particle RAM (played: applied only once the whole frame was read)
struct PlayedRange
{
    uint32_t at = 0;
    std::vector<uint8_t> bytes;
};
static void playRange(In &in, uint32_t fxRamSize, std::vector<PlayedRange> &ranges)
{
    uint32_t at = 0, n = 0;
    uint8_t holds = 0;
    in(at), in(n), in(holds);
    if (at < 0x1000 || at > fxRamSize || n == 0 || n > fxRamSize - at || holds > static_cast<uint8_t>(wotm::FxBytes::velocities) ||   // (the capture sends none of no bytes)
        (holds != 0 && n % 16u) || (holds == 0 ? n : n / 4u) > in.left())   // (a quantized vector takes at least 4 bytes)
        return in.fail();
    PlayedRange r;
    r.at = at;
    r.bytes.resize(n);
    if (holds == 0)
        in.bytes(r.bytes.data(), n);
    for (uint32_t i = 0; holds != 0 && i < n && in.ok(); i += 16u)
    {
        float v[4];
        holds == static_cast<uint8_t>(wotm::FxBytes::positions) ? wotm::particlePos(in, v) : wotm::particleVel(in, v);
        std::memcpy(r.bytes.data() + i, v, sizeof v);
    }
    if (in.ok())
        ranges.push_back(std::move(r));
}

// A thin spectator's copy of the particle RAM (the round trip's too): played frames write what their particles' drawing reads into it
static uint8_t *particleRam()
{
    static const std::unique_ptr<uint8_t[]> ram(new uint8_t[wotm::Particles::kShadowBytes]());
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

// The layouts this build's records have (wotm_scenestream.hpp Shape), the palettes' matrices as matrices or as bones (bonePalettes):
// every part in the order record writes it, each with its field list, so a part added, moved or changed changes it; a reader of another
// build refuses the record instead of reading shifted fields. The draw item is taken with its own lights and three point lights, so its
// whole list counts
static uint64_t layout(bool bones)
{
    auto of = [](bool bones) {
        wotm::scenestream::Shape sh;
        sh(uint64_t{});   // the level's signature, after the layout (record)
        const wotm::Snapshot s{};
        const wotm::M4 m{};
        wotm::DrawItem d;
        d.ownLight = true, d.ptN = 3;
        float v[4] = {};
        if (bones)   // the palettes
            sh(uint32_t{}), wotm::scenestream::bone(sh, m.m);
        else
            sh(Palette{m});
        sh(uint32_t{}), sh(m), sh(m.m), sh(static_cast<const wotm::DrawItem &>(d)), sh(uint32_t{});   // a list of items (recordItems)
        sh(s.sprites), sh(uint32_t{}), sh(wotm::ShadowBlocker{});   // sprites, shadows
        sh(s.screenRects), sh(s.screenPolys), sh(std::vector<wotm::TextQuad>{});   // bars and fades, HUD polygons, text
        sh(s.fx), sh(uint32_t{}), sh(uint32_t{}), sh(uint32_t{}), sh(uint8_t{}), wotm::particlePos(sh, v), wotm::particleVel(sh, v), sh(s.fxCam);   // particles
        sh(wotm::soundstream::State{});   // sounds
        sh(wotm::orbitturn::Report{});    // the orbit's report
        sh(s.anchors), sh(s.lights), sh(s.fog), sh(s.cam), sh(s.vctx), sh(s.g), sh(s.fields), sh(s.culled), sh(s.valid), sh(s.paused);
        return sh.id();
    };
    static const uint64_t matrices = of(false), asBones = of(true);
    return bones ? asBones : matrices;
}

// Where a recorded frame's bytes go (the round trip's report): where each part ends in the bytes (the palettes with the header before
// them), and how many things it holds
struct Sections
{
    enum Part { kPalettes, kItems, kSprites, kShadows, kRects, kPolys, kText, kParticles, kSound, kRest, kParts };
    size_t end[kParts] = {}, count[kParts] = {};
    size_t rangesAt = 0, rangesEnd = 0;   // the particle RAM ranges: from their count to the end of the last one
};

// What a thin frame carries besides the snapshot: the game text the font hooks sent last, what the game has playing, and its seat's
// orbit (a thin player of that seat turns its drawn camera by its own samples the copy has not run yet: wotm_orbitahead.hpp)
struct TextAndSound
{
    std::vector<wotm::TextQuad> text;
    wotm::soundstream::State sound;
    wotm::orbitturn::Report turn;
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
    const bool bones = bonePalettes();
    // the level this drawing is against (its files and level patch arena): a client whose own differs draws nothing of it
    o(kMagic), o(layout(bones)), o(wotm_levelpatch::levelSignature());
    o(static_cast<uint32_t>(pals.list.size()));
    for (const Palette *p : pals.list)
    {
        if (!bones)
        {
            o(*p);
            continue;
        }
        o(static_cast<uint32_t>(p->size()));
        for (const wotm::M4 &b : *p)
            wotm::scenestream::bone(o, b.m);
    }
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
    // (a chase seat's HUD block, bars 4 to 29, only in that seat's own frame)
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
    const std::vector<wotm::FxSystem> kNone;   // (not a static: the recording thread must make none, wotm_thin.inc Recorder)
    // no shadow copy (WOTM_FXLIVE): no particles; and no systems in this view, no RAM (the copy's other views can have some)
    const std::vector<wotm::FxSystem> &fx = s.fxRam && !s.fx.empty() ? s.fx : kNone;
    const wotm::Ram fxRam{s.fxRam.get(), s.fxRamSize};
    uint32_t ranges = 0;
    size_t particles = 0;
    if (!fx.empty())
        wotm::Particles::forEachRange(fxRam, fx, false, [&](uint32_t, uint32_t, wotm::FxBytes) { ++ranges; });
    o(fx);
    if (sections)
        sections->rangesAt = o.size();
    o(ranges);
    if (!fx.empty())
        wotm::Particles::forEachRange(fxRam, fx, false, [&](uint32_t at, uint32_t n, wotm::FxBytes holds) { recordRange(o, fxRam.p, at, n, holds); });
    if (sections)
        sections->rangesEnd = o.size();
    for (const wotm::FxSystem &f : fx)
        particles += static_cast<size_t>(std::max(f.n, 0));
    o(s.fxCam);   // the camera the particle RAM was built with, when it is not the frame's (a chase view)
    mark(Sections::kParticles, particles);
    o(more.sound);
    mark(Sections::kSound, more.sound.live.size());
    o(more.turn);
    o(s.anchors), o(s.lights), o(s.fog), o(s.cam), o(s.vctx);
    o(s.g), o(s.fields), o(s.culled), o(s.valid), o(s.paused);
    mark(Sections::kRest, 0);
    return o.take();
}

// The frame of the seat whose game slot is `seat` (wotm::seats::slotOfSeat): 1 to 3, the copy's game view of that number, with its HUD
// (the capture keeps it for a followed seat); 4 to 15, the chase camera's scene (g_chase, moved out when nothing else holds it), with
// its particles turned to it (fxCam) and, in a frame whose view is whole (a grapple, the victory pose), the frame-wide fades, as a
// player of that seat sees them. And the frame's enemy bars of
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
    else if (seat >= 4 && seat < 4 + wotm::chasecam::kSeats)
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
    if (seat <= 3)   // a game view's bars over the enemies follow their health icons (a chase view has none)
        out.anchors = s.anchors;
    out.fxRam = s.fxRam, out.fxRamSize = s.fxRamSize;
    out.fields = s.fields, out.paused = s.paused, out.hostT = s.hostT;
    return true;
}

// What a recorded frame never holds more of (the capture keeps to kMaxPendingBars and kMaxPendingAnchors, wotm_framecapture.inc): a
// played frame with more is refused, so a frame that is not the copy's cannot make the drawing that much work
constexpr size_t kMaxRects = 8192, kMaxPolys = 8192, kMaxText = 8192, kMaxAnchors = 128, kMaxPalettes = 4096;
constexpr size_t kPaletteMatrices = 32;   // a skinned item's bones index 32 (DrawItem::pal)
// the particle RAM ranges Particles::forEachRange gives a frame at most: 15 the drawing always reads, and up to 8 per system of fx[]
constexpr size_t kMaxRanges = 15 + 8 * wotm::fxaddr::count;

// back into a snapshot; false (and `s` not to be drawn) for bytes that are not a whole recorded frame
// false for another build's layout (`otherLayout` then true): its records are not this build's to read
// `nullFx`: set when the frame carried particles but Particles::shadowRam had no free pool slot
// `level`: the signature of the level the frame was drawn against (wotm_levelsig.hpp)
static bool play(const std::vector<uint8_t> &bytes, wotm::Snapshot &s, TextAndSound &more, bool *otherLayout = nullptr, bool *nullFx = nullptr,
                 uint64_t *level = nullptr)
{
    In in(bytes);
    uint32_t magic = 0, n = 0;
    uint64_t shape = 0, sig = 0;
    in(magic), in(shape);
    const bool bones = shape == layout(true);
    if (otherLayout)
        *otherLayout = in.ok() && magic == kMagic && shape != layout(false) && !bones;
    if (magic != kMagic || (shape != layout(false) && !bones))
        return false;
    in(sig);
    if (level)
        *level = sig;
    if (!count(in, n) || n > kMaxPalettes)
        return false;
    std::vector<std::shared_ptr<Palette>> pals;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
    {
        auto p = std::make_shared<Palette>();
        if (!bones)
            in(*p);
        else if (uint32_t k = 0; count(in, k) && k == kPaletteMatrices)
        {
            p->resize(k);
            for (wotm::M4 &b : *p)
                wotm::scenestream::bone(in, b.m);
        }
        if (p->size() != kPaletteMatrices)   // every bone a skinned item's codes index
            in.fail();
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
    if (s.screenRects.size() > kMaxRects || s.screenPolys.size() > kMaxPolys || more.text.size() > kMaxText)
        in.fail();
    // the particle RAM ranges go into this spectator's own copy of the RAM (never the game's), and its drawing reads a shadow copy of it
    in(s.fx);
    std::vector<bool> seen(wotm::fxaddr::count);
    for (const wotm::FxSystem &f : s.fx)   // a system of fx[] once, with no more particles than the capture keeps
    {
        if (f.index < 0 || f.index >= static_cast<int>(wotm::fxaddr::count) || seen[static_cast<size_t>(f.index)] ||
            f.base != wotm::fxaddr::fx + f.index * wotm::fxaddr::stride || f.n < 0 || f.n > 1024)
        {
            in.fail();
            break;
        }
        seen[static_cast<size_t>(f.index)] = true;
    }
    if (!count(in, n) || n > kMaxRanges)
        return false;
    std::vector<PlayedRange> ranges;
    for (uint32_t i = 0; i < n && in.ok(); ++i)
        playRange(in, wotm::Particles::kShadowBytes, ranges);
    in(s.fxCam);
    in(more.sound);
    in(more.turn);
    in(s.anchors), in(s.lights), in(s.fog), in(s.cam), in(s.vctx);
    in(s.g), in(s.fields), in(s.culled), in(s.valid), in(s.paused);
    if (s.anchors.size() > kMaxAnchors || !in.done())
        return false;
    uint8_t *fxRam = particleRam();   // the whole frame read: its particle bytes go in
    for (const PlayedRange &r : ranges)
        std::memcpy(fxRam + r.at, r.bytes.data(), r.bytes.size());
    // shadowRam writes the views' previous matrices over their range: the copy's, which came in it. Without a shadow copy (all of them
    // still held) no particles: the drawing would read the game's RAM, stopped at the fight's first frame
    if (!s.fx.empty())
        s.fxRam = wotm::Particles::shadowRam(wotm::Ram{fxRam, wotm::Particles::kShadowBytes}, s.fx,
                                             reinterpret_cast<const float *>(fxRam + wotm::fxaddr::viewPrevMat));
    if (!s.fx.empty() && !s.fxRam && nullFx)
        *nullFx = true;
    if (!s.fxRam)
        s.fx.clear();
    s.fxRamSize = s.fxRam ? wotm::Particles::kShadowBytes : 0;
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

// The orbit report of seat `seat`'s frame: camera `seat` (seats 1 to 4 are the game's views 0 to 3), when it follows that seat's monster
static wotm::orbitturn::Report seatTurn(int seat)
{
    wotm::orbitturn::Report r;
    int slot = -1;
    if (seat < 0 || seat > 3 || !wotmOrbitReport(seat, slot, r) || slot != seat)
        return {};
    return r;
}

// A thin player's presses, shown at once at the bottom of the screen while the server's frame with them is on its way: a ring per
// button, in a pad's layout (face buttons in a diamond, the shoulders above), that grows and fades over kEchoSec
constexpr double kEchoSec = 0.25;
struct Echo
{
    uint16_t buttons;
    double at;
};
static std::mutex g_echoM;
static std::vector<Echo> g_echo;
static double nowSec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
constexpr uint16_t kEchoButtons = 0xFF00u;   // the face buttons and the shoulders (drawEcho's)
// returns how many of the buttons it shows
static unsigned echoPresses(uint16_t buttons)
{
    buttons &= kEchoButtons;
    if (!buttons)
        return 0;
    std::lock_guard<std::mutex> lk(g_echoM);
    const double now = nowSec();
    g_echo.erase(std::remove_if(g_echo.begin(), g_echo.end(), [&](const Echo &e) { return now - e.at > kEchoSec; }), g_echo.end());
    g_echo.push_back({buttons, now});
    unsigned n = 0;
    for (uint16_t b = buttons; b; b &= static_cast<uint16_t>(b - 1))
        ++n;
    return n;
}
// the present, over the game's frame (`frame`, in window pixels); `r`: a ring's radius
static void drawEcho(const Rectangle &frame, int r)
{
    struct Button
    {
        uint16_t bit;
        float dx, dy;   // from the diamond's center, in radii
        Color color;
    };
    static const Button kButtons[] = {
        {0x1000, 0.f, -1.8f, Color{60, 216, 154, 255}},   // triangle
        {0x2000, 1.8f, 0.f, Color{232, 74, 74, 255}},     // circle
        {0x4000, 0.f, 1.8f, Color{90, 140, 240, 255}},    // cross
        {0x8000, -1.8f, 0.f, Color{224, 120, 200, 255}},  // square
        {0x0400, -3.6f, -3.2f, Color{200, 200, 200, 255}},  // L1
        {0x0800, 3.6f, -3.2f, Color{200, 200, 200, 255}},   // R1
        {0x0100, -5.4f, -3.2f, Color{150, 150, 150, 255}},  // L2
        {0x0200, 5.4f, -3.2f, Color{150, 150, 150, 255}},   // R2
    };
    std::lock_guard<std::mutex> lk(g_echoM);
    const double now = nowSec();
    g_echo.erase(std::remove_if(g_echo.begin(), g_echo.end(), [&](const Echo &e) { return now - e.at > kEchoSec; }), g_echo.end());
    const float cx = frame.x + 0.5f * frame.width, cy = frame.y + frame.height - 7.f * static_cast<float>(r);   // above the game's WINS line
    for (const Echo &e : g_echo)
    {
        const float t = static_cast<float>((now - e.at) / kEchoSec);
        if (t < 0.f || t > 1.f)
            continue;
        for (const Button &b : kButtons)
            if (e.buttons & b.bit)
            {
                Color c = b.color;
                c.a = static_cast<unsigned char>(230.f * (1.f - t));
                const float x = cx + b.dx * static_cast<float>(r), y = cy + b.dy * static_cast<float>(r), rad = static_cast<float>(r) * (1.f + 0.6f * t);
                DrawRing(Vector2{x, y}, rad * 0.7f, rad, 0.f, 360.f, 24, c);
            }
    }
}

// WOTM_THIN_HOSTILE=1 with the round trip (tools/thin_hostile_selftest.sh): once, frames made hostile from this one, each with one
// thing the copy never records, must be refused with the particle RAM a thin spectator keeps left as it was, and this one must play.
// One line per case, then the game stops
static void hostileSelfTest(const wotm::Snapshot &s, const TextAndSound &more, int view)
{
    int right = 0, cases = 0;
    auto ramHash = [] {
        const uint8_t *r = particleRam();
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i + 8 <= wotm::Particles::kShadowBytes; i += 8)
        {
            uint64_t v;
            std::memcpy(&v, r + i, sizeof v);
            h = (h ^ v) * 1099511628211ull;
        }
        return h;
    };
    auto expect = [&](const char *name, const std::vector<uint8_t> &bytes, bool plays) {
        const uint64_t before = ramHash();
        wotm::Snapshot back;
        TextAndSound backMore;
        const bool played = play(bytes, back, backMore);
        const bool kept = played || ramHash() == before;
        const bool ok = played == plays && kept;
        right += ok ? 1 : 0, ++cases;
        std::fprintf(stderr, "[thin] hostile frame: %s: %s%s%s\n", name, played ? "played" : "refused", kept ? "" : ", the particle RAM changed",
                     ok ? "" : (plays ? ": FAILED, expected played" : ": FAILED, expected refused with the particle RAM as it was"));
    };
    Sections sections;
    const std::vector<uint8_t> own = record(s, more, view, &sections);
    // cut short after its particles first: the particle RAM still holds the frame before's, which these would change
    expect("cut short after its particles", std::vector<uint8_t>(own.begin(), own.begin() + static_cast<ptrdiff_t>(sections.end[Sections::kParticles])),
           false);
    expect("the game's frame", own, true);
    {
        wotm::Snapshot h = s;
        bool any = false;
        for (wotm::DrawItem &d : h.items)
            if (d.pal && !any)
            {
                auto p = std::make_shared<Palette>(*d.pal);
                p->resize(31);
                d.pal = p, any = true;
            }
        if (any)
            expect("a palette of 31 matrices (bones index 32)", record(h, more, view), false);
    }
    if (!s.fx.empty())
    {
        wotm::Snapshot h = s;
        h.fx.push_back(h.fx.front());
        expect("a particle system twice", record(h, more, view), false);
    }
    {
        wotm::Snapshot h = s;
        h.fx.clear();
        for (uint32_t i = 0; i <= wotm::fxaddr::count; ++i)
        {
            wotm::FxSystem f{};
            f.index = static_cast<int>(i % wotm::fxaddr::count);
            f.base = wotm::fxaddr::fx + static_cast<uint32_t>(f.index) * wotm::fxaddr::stride;
            h.fx.push_back(f);
        }
        expect("more particle systems than fx[] has", record(h, more, view), false);
    }
    {
        wotm::Snapshot h = s;
        h.screenRects.resize(kMaxRects + 1);
        expect("more bars and fades than a frame holds", record(h, more, -1), false);
    }
    {
        wotm::Snapshot h = s;
        h.screenPolys.resize(kMaxPolys + 1);
        expect("more HUD polygons than a frame holds", record(h, more, view), false);
    }
    {
        TextAndSound m = more;
        m.text.resize(kMaxText + 1);
        expect("more text than a frame holds", record(s, m, view), false);
    }
    {
        wotm::Snapshot h = s;
        h.anchors.resize(kMaxAnchors + 1);
        expect("more health icons than a frame holds", record(h, more, view), false);
    }
    // the game's frame with other particle RAM ranges in place of its own: `ranges` empty ones (at, n 0) or of one raw byte
    auto withRanges = [&](uint32_t ranges, uint32_t bytes) {
        Out o;
        o(ranges);
        const uint8_t one = 0;
        for (uint32_t i = 0; i < ranges; ++i)
        {
            o(0x10000u + i), o(bytes), o(static_cast<uint8_t>(wotm::FxBytes::raw));
            if (bytes)
                o.bytes(&one, 1);
        }
        const std::vector<uint8_t> mid = o.take();
        std::vector<uint8_t> h(own.begin(), own.begin() + static_cast<ptrdiff_t>(sections.rangesAt));
        h.insert(h.end(), mid.begin(), mid.end());
        h.insert(h.end(), own.begin() + static_cast<ptrdiff_t>(sections.rangesEnd), own.end());
        return h;
    };
    expect("no particle RAM ranges (the frame put together this way plays)", withRanges(0, 0), true);
    expect("a particle RAM range of no bytes", withRanges(1, 0), false);
    expect("more particle RAM ranges than a frame holds", withRanges(static_cast<uint32_t>(kMaxRanges) + 1u, 1), false);
    std::fprintf(stderr, "[thin] hostile frames: %d of %d cases right\n", right, cases);
    wotmRequestStop();
}

// The server copy's recording thread (WOTM_THIN_STREAM, not the round trip): the game thread hands it each seat's frame once it holds
// nothing the game changes later (the snapshot's lists are the copy's own, its particle RAM a shadow buffer the pool reuses only once
// nobody holds it, its palettes made fresh every frame), and the thread records and sends it in the order handed. Recording 16 seats is
// about 2.6 ms a frame (docs/investigacoes/2026-12-08/thin-copy-cost), off the thread that must keep 30 frames a second.
// WOTM_THIN_RECORDSYNC=1 records on the game thread as before; WOTM_THIN_CHECKTHREAD=1 records each frame on both threads and counts the
// frames that differ ([thin] recording thread line): tools/thin_record_check.sh
static bool recordThreaded()
{
    static const bool on = streaming() && !selftest() && !envOn("WOTM_THIN_RECORDSYNC");
    return on;
}
struct RecordJob
{
    uint32_t sent = 0;   // the frame's number (the copy's own count)
    int seat = 0, view = 0;
    wotm::Snapshot snap;
    TextAndSound more;
    std::vector<uint8_t> expect;   // WOTM_THIN_CHECKTHREAD: the game thread's recording of it
};
class Recorder
{
public:
    // what the thread recorded since the last report: seat 1's frames and the other seats', bytes and time
    struct Stats
    {
        unsigned frames = 0, seatFrames = 0, checked = 0, differ = 0;
        double ms = 0, bytes = 0, bytesMax = 0, seatMs = 0, seatBytes = 0;
    };
    // hands a frame's seat over (wotm::OrderedWorker: in order, at most kBehind frames behind, the one it records included)
    void push(RecordJob &&j)
    {
        const uint32_t frame = j.sent;
        worker_.push(frame, std::move(j));
    }
    Stats take()
    {
        std::lock_guard<std::mutex> lk(m_);
        Stats s = stats_;
        stats_ = {};
        return s;
    }
    // the copy stops (once, on the game thread: netFail or WOTM_THIN_EXITAT): the frames handed over are recorded and sent, the thread ends
    void finish()
    {
        worker_.finish();
        std::fprintf(stderr, "[thin] recording thread finished: %llu frames recorded and sent, %zu left\n",
                     static_cast<unsigned long long>(worker_.done()), worker_.left());
    }

private:
    static constexpr uint32_t kBehind = 2;   // frames the thread may be behind, the one it records included (the particle RAM pool holds 6)
    void run(RecordJob &j)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<uint8_t> bytes = record(j.snap, j.more, j.view);
        const double ms = msSince(t0);
        j.snap = {}, j.more = {};   // its particle RAM buffer goes back to the pool before the frame is sent
        wotmNetSendScene(j.sent, bytes, static_cast<uint8_t>(j.seat));
        std::lock_guard<std::mutex> lk(m_);
        if (!j.expect.empty())
            ++stats_.checked, stats_.differ += bytes != j.expect;
        if (j.seat == 0)
            ++stats_.frames, stats_.ms += ms, stats_.bytes += static_cast<double>(bytes.size()),
                stats_.bytesMax = std::max(stats_.bytesMax, static_cast<double>(bytes.size()));
        else
            ++stats_.seatFrames, stats_.seatMs += ms, stats_.seatBytes += static_cast<double>(bytes.size());
    }
    std::mutex m_;
    Stats stats_;
    wotm::OrderedWorker<RecordJob> worker_{[this](RecordJob &j) { run(j); }, kBehind};   // last: joined first when this goes
};
// A function static made after the match connection (a namespace static of wotm_sync.inc), so it goes first at exit: its thread is
// joined while the connection it sends through is still there. Nothing the thread runs makes a function static of its own (it would go
// before this one). netFail finishes it before _Exit, which runs no destructor; SIGTERM (the server ending its copy) drops the frames
// still in hand
static Recorder &recorder()
{
    static Recorder r;
    return r;
}
// a seat's frame for the copy's stream: to the recording thread, or recorded and sent here (WOTM_THIN_RECORDSYNC); the bytes recorded
// here are returned (empty when the thread records them)
static std::vector<uint8_t> streamSeat(uint32_t sent, int seat, int view, wotm::Snapshot &&snap, TextAndSound &&more)
{
    if (!recordThreaded())
    {
        std::vector<uint8_t> bytes = record(snap, more, view);
        wotmNetSendScene(sent, bytes, static_cast<uint8_t>(seat));
        return bytes;
    }
    static const bool check = envOn("WOTM_THIN_CHECKTHREAD");
    RecordJob j;
    j.sent = sent, j.seat = seat, j.view = view;
    if (check)
        j.expect = record(snap, more, view);
    j.snap = std::move(snap), j.more = std::move(more);
    recorder().push(std::move(j));
    return {};
}

// The monster of game slot `seat` (TheGame::m_monsters[seat]: 0 to 3 the game's players, 4 to 29 its AIs, past 15 on the past-16 table;
// wotm::seats::slotOfSeat)
static uint32_t seatMonster(const wotm::Ram &ram, int seat) { return ram.u32(wotm::bigfight::monsterEntryAddr(wotm::sym::shellGame, uint32_t(seat))); }
// The area of interest's radius (WOTM_THIN_AOI, or WOTM_THIN_AOI_BIGMAP while the big-map gate is on; world units; 0: none): each
// seat's frame is cut to it around its own camera. Game thread (it reads the gate)
static float aoiRadius()
{
    static const float stock = wotm::aoi::radiusFrom(std::getenv("WOTM_THIN_AOI"));
    static const float bigMap = wotm::aoi::radiusFrom(std::getenv("WOTM_THIN_AOI_BIGMAP"));
    return wotm::aoi::radiusFor(stock, bigMap, g_wotmBigMap);
}
// `f` cut to the area around its camera: a particle system stays while any of its particles is inside (their positions in the frame's
// particle RAM); seat `seat`'s own monster always stays
static wotm::aoi::Dropped cutToArea(wotm::Snapshot &f, const wotm::Ram &ram, int seat)
{
    if (!f.cam.ok)
        return {};
    const uint8_t *fxRam = f.fxRam.get();
    const size_t size = f.fxRamSize;
    return wotm::aoi::cut(f, wotm::aoi::around(f.cam.pos, aoiRadius()), [&](const wotm::FxSystem &sys, const wotm::aoi::Area &a) {
        if (!fxRam || uint64_t(sys.base) + wotm::fxoff::pos + 4u > size)
            return true;
        uint32_t at = 0;
        std::memcpy(&at, fxRam + sys.base + wotm::fxoff::pos, sizeof at);
        return wotm::aoi::anyParticleInside(a, fxRam, size, at, sys.n);
    }, ram.u32(seatMonster(ram, seat) + 0xC));   // Monster::m_cs
}

// Seat `seat`'s listener as the game has one with a single player (calcDualMonoMixVolPan): the ears are its frame's camera, or its
// monster with gUseEarsOnMonster, and the pan goes by its monster's place and heading (TheGame::m_monsters[seat]: _cs::trans and rot.z)
static wotm::soundstream::Listener seatListener(const wotm::Ram &ram, const wotm::GameCamera &cam, int seat)
{
    wotm::soundstream::Listener l;   // not ok (the copy's mix) without a camera or a monster
    std::copy(std::begin(cam.pos), std::end(cam.pos), l.ears);
    const uint32_t m = seatMonster(ram, seat);
    const uint32_t cs = ram.ok(m, 0x10) ? ram.u32(m + 0xC) : 0u;   // Monster::m_cs
    if (!cam.ok || !ram.ok(cs, 0x70))
        return l;
    l.ok = true;
    for (int i = 0; i < 3; ++i)
        l.at[i] = ram.f32(cs + 0x10 + 4u * uint32_t(i));
    l.heading = ram.f32(cs + 0x68);
    if (ram.u32(wotm::sym::gUseEarsOnMonster))
        std::copy(std::begin(l.at), std::end(l.at), l.ears);
    return l;
}

// A seat's frames packed as the server packs them for a client following that seat (against that seat's frame before), whole and part
// by part (each part against its own the frame before): the round trip's report and WOTM_THIN_BYTESLOG
struct SeatPackers
{
    wotm_net::scenezip::Packer whole, parts[Sections::kParts];
};
struct PackedFrame
{
    bool ok = false, alone = false;   // packed; packed alone (the first frame and one every scenezip::kKeyEvery)
    size_t size = 0, whole = 0, raw[Sections::kParts] = {}, packed[Sections::kParts] = {};
    double ms = 0;   // packing the whole
};
// a seat's packers, made on first use: only the round trip packs (a copy that streams makes none)
static SeatPackers &seatPackers(int seat)
{
    static std::unique_ptr<SeatPackers> all[4 + wotm::chasecam::kSeats];
    if (!all[seat])
        all[seat] = std::make_unique<SeatPackers>();
    return *all[seat];
}
// WOTM_THIN_BYTESLOG is on: the other seats' frames are packed part by part too
static bool bytesLog()
{
    static const bool on = [] { const char *p = std::getenv("WOTM_THIN_BYTESLOG"); return p && *p; }();
    return on;
}
// `parts`: each part too (seat 1's for the report, the others' only for the byte log)
static PackedFrame packSeat(SeatPackers &pk, uint32_t frame, const std::vector<uint8_t> &bytes, const Sections &sections, bool parts)
{
    PackedFrame f;
    f.size = bytes.size();
    std::vector<uint8_t> out;
    const auto t = std::chrono::steady_clock::now();
    const bool whole = pk.whole.pack(frame, bytes, out);
    f.ms = msSince(t);
    if (whole)
        f.ok = true, f.alone = out[0] == 0, f.whole = out.size();
    for (int p = 0; p < Sections::kParts && parts; ++p)
    {
        const size_t begin = p ? sections.end[p - 1] : 0u;
        const std::vector<uint8_t> part(bytes.begin() + static_cast<ptrdiff_t>(begin), bytes.begin() + static_cast<ptrdiff_t>(sections.end[p]));
        f.raw[p] = part.size();
        if (pk.parts[p].pack(frame, part, out))
            f.packed[p] = out.size();
    }
    return f;
}

// WOTM_THIN_BYTESLOG=<file> (the round trip only): one CSV row per seat's frame, its bytes raw and packed, whole and part by part, and
// each part's count of things (tools/thin_bytes.py gives the median and 95th percentile of each)
static void logBytes(uint32_t frame, int seat, const PackedFrame &f, const Sections &sections)
{
    static const char *const kSlugs[Sections::kParts] = {"palettes", "items", "sprites", "shadows", "rects", "polys", "text", "particles",
                                                         "sound", "rest"};
    static FILE *const out = [] {
        const char *path = std::getenv("WOTM_THIN_BYTESLOG");
        FILE *o = path && *path ? std::fopen(path, "w") : nullptr;
        if (path && *path && !o)
            std::fprintf(stderr, "[thin] WOTM_THIN_BYTESLOG: cannot write %s\n", path);
        if (o)
        {
            std::setvbuf(o, nullptr, _IOFBF, BUFSIZ);   // flushed a row at a time: the measuring runs end the game with a signal
            std::fprintf(o, "frame,seat,alone,raw,packed");
            for (const char *s : kSlugs)
                std::fprintf(o, ",%s_raw,%s_packed,%s_n", s, s, s);
            std::fprintf(o, "\n");
        }
        return o;
    }();
    if (!out || !f.ok)
        return;
    std::fprintf(out, "%u,%d,%d,%zu,%zu", frame, seat + 1, f.alone ? 1 : 0, f.size, f.whole);
    for (int p = 0; p < Sections::kParts; ++p)
        std::fprintf(out, ",%zu,%zu,%zu", f.raw[p], f.packed[p], sections.count[p]);
    std::fprintf(out, "\n");
    std::fflush(out);
}

// A captured frame on its way to the present (wotmCollectFrame): the copy sends it; the round-trip check swaps it for what came back.
// Every seat's frame is cut to its area of interest (the copy is headless: the cut frame is drawn by nobody but the round trip) and
// carries the copy's sounds mixed for that seat's listener
static void captured(wotm::Snapshot &s, const wotm::Ram &ram)
{
    if (!recording())
        return;
    {   // diag (not for merge): free _cs at the first recorded frame, then the fewest every 900 recorded frames
        static unsigned calls = 0, low = 5000, lowAll = 5000, first = 0;
        unsigned f = 0;
        for (uint32_t head = wotm::sym::x_6CsPool_m_inactiveList, node = ram.u32(head + 4u); node != head && node && ram.ok(node, 8) && ram.u32(node) && f < 5000;
             node = ram.u32(node + 4u))
            ++f;
        if (calls++ == 0)
        {
            first = f;
            unsigned missing = 0;
            const uint32_t game = wotm::sym::shellGame, n = ram.u32(game + 0x1203D4u);
            for (uint32_t i = 0; i < n && i < 30; ++i)
            {
                const uint32_t m = ram.u32(wotm::bigfight::monsterEntryAddr(game, i));
                missing += !(ram.ok(m, 0x10) && ram.u32(m + 0xC));
            }
            std::fprintf(stderr, "[diag] cspool first recorded frame: free %u, %u monsters, %u without a _cs\n", f, n, missing);
        }
        low = std::min(low, f), lowAll = std::min(lowAll, f);
        if (calls % 900u == 0)
        {
            std::fprintf(stderr, "[diag] cspool recorded frame %u: free %u, fewest %u in the last 900, fewest %u overall, %u used past the first frame at most\n",
                         calls, f, low, lowAll, first - lowAll);
            low = 5000;
        }
    }
    static bool diagCs = false;   // diag (not for merge): CsPool lists and each slot's _cs, once at frame 300
    if (!diagCs && ram.u32(wotm::sym::g_frame) >= 300u)
    {
        diagCs = true;
        auto count = [&](uint32_t head) {
            unsigned n = 0;
            for (uint32_t node = ram.u32(head + 4u); node != head && node && ram.ok(node, 8) && ram.u32(node) && n < 5000; node = ram.u32(node + 4u))
                ++n;
            return n;
        };
        const uint32_t game = wotm::sym::shellGame, base = wotm::sym::x_6CsPool_m_csPool;
        std::fprintf(stderr, "[diag] cspool free %u active %u hp %u of 1024; numSlots %u\n", count(wotm::sym::x_6CsPool_m_inactiveList),
                     count(wotm::sym::x_6CsPool_m_activeList), count(wotm::sym::x_6CsPool_m_HPActiveList), ram.u32(game + 0x1203D4u));
        for (uint32_t i = 0; i < ram.u32(game + 0x1203D4u) && i < 30; ++i)
        {
            const uint32_t m = ram.u32(wotm::bigfight::monsterEntryAddr(game, i));
            const uint32_t cs = ram.ok(m, 0x10) ? ram.u32(m + 0xC) : 0u;
            std::fprintf(stderr, "[diag] slot %u m_cs 0x%08X pool index %d\n", i, cs, cs ? int((cs - base) / 176u) : -1);
        }
    }
    static unsigned frames = 0, bad = 0;
    static double bytesSum = 0, bytesMax = 0, recordMs = 0, playMs = 0, packedSum = 0, packMs = 0;
    static double partRaw[Sections::kParts] = {}, partPacked[Sections::kParts] = {}, partCount[Sections::kParts] = {};
    static wotm::aoi::Dropped cutSum;   // what the area of interest left out of the frames since the last report
    // the sounds placed for seat 0, checked against the game's own mix where that is a single listener's (one player in its slots)
    static unsigned placed = 0, oneListener = 0, sameAsGame = 0;
    static double volOff = 0, panOff = 0, volOffMax = 0, panOffMax = 0;   // and how far the others are from the game's
    static std::map<uint32_t, std::pair<int32_t, int32_t>> gameMix;   // each placed sound's volume and pan as the game last set them
    auto addCut = [](const wotm::aoi::Dropped &d) {
        cutSum.items += d.items, cutSum.sprites += d.sprites, cutSum.shadows += d.shadows, cutSum.fx += d.fx;
    };
    Sections sections;
    const auto t0 = std::chrono::steady_clock::now();
    addCut(cutToArea(s, ram, 0));
    TextAndSound more;
    wotm_live::liveText(more.text);
    const wotm::soundstream::State &copySound = wotmSoundLive();   // as the copy's game mixes it
    more.sound = wotm::soundstream::placedFor(copySound, seatListener(ram, s.cam, 0));
    {
        const bool single = ram.u32(wotm::sym::shellGame + 0x1203D8u) == 1u;   // TheGame::m_numMonsters
        for (size_t i = 0; i < copySound.live.size(); ++i)
            if (copySound.live[i].place.on)
            {
                ++placed;
                const wotm::soundstream::Live &game = copySound.live[i], &mine = more.sound.live[i];
                // checked in the frame the game set it (a sound keeps the mix it started with while its listener moves on)
                const auto was = gameMix.find(game.handle);
                const bool set = was == gameMix.end() || was->second != std::make_pair(game.vol, game.pan);
                gameMix[game.handle] = {game.vol, game.pan};
                if (!single || !set)
                    continue;
                ++oneListener;
                const int pan = std::abs(game.pan - mine.pan) % 360;   // the game's atan2f against the host's: a degree apart at most
                sameAsGame += std::abs(game.vol - mine.vol) <= 1 && std::min(pan, 360 - pan) <= 1;
                volOff += std::abs(game.vol - mine.vol), volOffMax = std::max<double>(volOffMax, std::abs(game.vol - mine.vol));
                panOff += std::min(pan, 360 - pan), panOffMax = std::max<double>(panOffMax, std::min(pan, 360 - pan));
            }
    }
    more.turn = seatTurn(0);
    const int view = wotm_live::localView();   // once: a spectator's keys can change it meanwhile
    static uint32_t sent = 0;   // the frames' own count: the game's frame counter (g_frame) starts again with every round
    ++sent;
    std::vector<uint8_t> bytes;   // seat 1's frame (the recording thread's, handed over after the other seats: they are cut from it)
    if (!recordThreaded())
    {
        bytes = record(s, more, view, &sections);
        recordMs += msSince(t0);
        bytesSum += static_cast<double>(bytes.size());
        bytesMax = std::max(bytesMax, static_cast<double>(bytes.size()));
        if (streaming())
            wotmNetSendScene(sent, bytes, 0);
    }
    // the other seats thin spectators follow, each from its view (the round trip times them, and so does a stream with no match to send
    // to, which measures the copy's cost: WOTM_THIN_SEATS)
    static const uint32_t testSeats = [] { const char *e = std::getenv("WOTM_THIN_SEATS"); return static_cast<uint32_t>(e ? std::strtoul(e, nullptr, 0) : 0u); }();
    const uint32_t seatsWanted = streaming() && wotmNetRunning() ? wotmNetSceneSeats() : testSeats;
    static double seatMs = 0, seatBytes = 0, seatPacked = 0;
    static unsigned seatFrames = 0;
    for (int seat = 1; seat < 4 + wotm::chasecam::kSeats; ++seat)
    {
        wotm::Snapshot seatSnap;
        const int slot = wotm::seats::slotOfSeat(seat, wotm::seats::envGamePlayers());   // the seat's view and monster
        // a seat followed since the frame before: its HUD is kept from now (g_seats), so its first frame is the next one
        if (!(((seatsWanted & g_seats) >> seat) & 1u) || !seatSnapshot(s, slot, seatSnap))
            continue;
        const auto ts = std::chrono::steady_clock::now();
        addCut(cutToArea(seatSnap, ram, slot));
        TextAndSound seatMore;
        if (slot >= 4 && !s.vctx.shared())   // a chase seat in a whole view: the frame's text (the pad seats have none of their own)
            seatMore.text = more.text;
        else
            wotm_live::viewText(slot, seatMore.text);
        seatMore.sound = wotm::soundstream::placedFor(copySound, seatListener(ram, seatSnap.cam, slot));
        seatMore.turn = seatTurn(slot);
        if (recordThreaded())
        {
            streamSeat(sent, seat, slot, std::move(seatSnap), std::move(seatMore));
            continue;
        }
        Sections seatSections;
        const std::vector<uint8_t> seatBytes1 = record(seatSnap, seatMore, slot, &seatSections);
        seatMs += msSince(ts), seatBytes += static_cast<double>(seatBytes1.size()), ++seatFrames;
        if (streaming())
            wotmNetSendScene(sent, seatBytes1, static_cast<uint8_t>(seat));
        if (selftest())   // packed as the server packs it for a client following that seat, against that seat's frame before
        {
            const PackedFrame f = packSeat(seatPackers(seat), sent, seatBytes1, seatSections, bytesLog());
            seatPacked += static_cast<double>(f.whole);
            logBytes(sent, seat, f, seatSections);
        }
    }
    if (recordThreaded())   // headless, nobody draws the captured frame: the thread takes it whole, else a copy
        streamSeat(sent, 0, view, wotmHeadless() ? std::move(s) : wotm::Snapshot(s), std::move(more));
    // test only (tools/copy_selftest.sh --thin-exit): the copy ends as it does when its match stops (wotm_sync.inc netFail), while its
    // recording thread holds frames and its match connection is up: the thread sends them and ends, then the process ends at once
    static const long exitAt = [] { const char *e = std::getenv("WOTM_THIN_EXITAT"); return e ? std::atol(e) : 0L; }();
    if (exitAt > 0 && sent == static_cast<uint32_t>(exitAt))
    {
        std::fprintf(stderr, "[thin] WOTM_THIN_EXITAT: the copy exits at its frame %u\n", sent);
        wotmThinFinish();
        std::fflush(nullptr);
        std::_Exit(3);
    }
    for (auto &ch : g_chase)
        ch.reset();
    g_seats = seatsWanted;   // the hooks keep these views' HUD, and the capture draws these chase views, from the next frame
    static bool hostileDone = false;
    if (selftest() && !hostileDone && frames >= 120u && !s.fx.empty() && envOn("WOTM_THIN_HOSTILE"))
    {
        hostileDone = true;
        hostileSelfTest(s, more, view);
    }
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
        // gets fewer frames than are captured packs each against an older one, a little bigger), and each part alone against its own the
        // frame before
        const PackedFrame f = packSeat(seatPackers(0), sent, bytes, sections, true);
        packedSum += static_cast<double>(f.whole);
        packMs += f.ms;
        for (int p = 0; p < Sections::kParts; ++p)
        {
            partRaw[p] += static_cast<double>(f.raw[p]);
            partCount[p] += static_cast<double>(sections.count[p]);
            partPacked[p] += static_cast<double>(f.packed[p]);
        }
        logBytes(sent, 0, f, sections);
    }
    if (++frames % 300u == 0u)
    {
        if (recordThreaded())   // what the recording thread did since the last report
        {
            const Recorder::Stats st = recorder().take();
            recordMs = st.ms * 300.0 / std::max(st.frames, 1u), bytesSum = st.bytes * 300.0 / std::max(st.frames, 1u), bytesMax = st.bytesMax;
            seatMs = st.seatMs, seatBytes = st.seatBytes, seatFrames = st.seatFrames;
            std::fprintf(stderr, "[thin] recording thread: %u frames checked, %u differ (seat 1: %u frames recorded, other seats: %u)\n",
                         st.checked, st.differ, st.frames, st.seatFrames);
        }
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
        if (seatFrames)   // the other seats followed, each drawn from its view (packed only in the round trip); a chase view's collection on top
        {
            char packedText[32] = "";
            if (selftest())
                std::snprintf(packedText, sizeof packedText, " (%.1f packed)", seatPacked / seatFrames / 1024.0);
            std::fprintf(stderr, "[thin] other seats: %u frames drawn, %.2f ms and %.1f KB each%s; %u chase views collected, %.2f ms each\n",
                         seatFrames, seatMs / seatFrames, seatBytes / seatFrames / 1024.0, packedText, g_chaseFrames,
                         g_chaseFrames ? g_chaseMs / g_chaseFrames : 0.0);
        }
        if (aoiRadius() > 0.f)   // every seat's frames together
            std::fprintf(stderr, "[thin] area of interest %.0f: left out %zu draw items, %zu sprites, %zu shadows and %zu particle systems\n",
                         aoiRadius(), cutSum.items, cutSum.sprites, cutSum.shadows, cutSum.fx);
        if (placed)   // seat 0's: with one player the game's mix is a single listener's, and placing it again must give the same
            std::fprintf(stderr, "[thin] sounds placed for their seat: %u, %u set by the game with one player, %u of those as the game mixed them; "
                                 "off by %.1f of 1024 in volume (at most %.0f) and %.1f degrees of pan (at most %.0f) on average\n",
                         placed, oneListener, sameAsGame, oneListener ? volOff / oneListener : 0.0, volOffMax,
                         oneListener ? panOff / oneListener : 0.0, panOffMax);
        cutSum = {};
        placed = oneListener = sameAsGame = 0;
        volOff = panOff = volOffMax = panOffMax = 0;
        for (auto it = gameMix.begin(); it != gameMix.end();)   // sounds that ended
            it = std::any_of(copySound.live.begin(), copySound.live.end(), [&](const auto &l) { return l.handle == it->first; }) ? std::next(it)
                                                                                                                              : gameMix.erase(it);
        seatMs = seatBytes = seatPacked = 0, seatFrames = 0;
        g_chaseMs = 0, g_chaseFrames = 0;
        bytesSum = bytesMax = recordMs = playMs = packedSum = packMs = 0;
        bad = 0;
    }
}
} // namespace wotm_thin

// WOTM_THIN=1 (MATCH thin=1): this game only draws the server copy's frames. It loads the fight's level as a spectator does, then at
// the fight's first frame boundary (wotm_overrides.cpp) stops its game here and publishes each frame that arrives, until the match ends
// the seats a thin spectator follows on this copy (wotm_overrides.cpp: the chase HUD of seats 5 to 30)
uint32_t wotmThinSeats() { return wotm_thin::g_seats; }

// the copy's match stops (wotm_sync.inc netFail, before the process ends without its statics): the frames handed to the recording
// thread are sent, and the thread ends
// the recording thread ends after sending what it holds; a copy that records on its game thread (WOTM_THIN_RECORDSYNC, or no thin
// stream) has none to make or finish
void wotmThinFinish()
{
    if (wotm_thin::recordThreaded())
        wotm_thin::recorder().finish();
}

bool wotmThin()
{
    static const bool on = wotm_thin::envOn("WOTM_THIN");
    return on;
}

bool wotmStreamFirst()
{
    static const bool on = wotmThin() && wotm_thin::envOn("WOTM_NETJOIN") && wotm_thin::envOn("WOTM_STREAMFIRST") &&
                           !wotm_thin::envOn("WOTM_NETWATCH");
    return on;
}
// A clock member (or promoted stream-first joiner) behind WOTM_STREAMFIRST=1 that can be demoted to the copy's stream on proto::Demote
bool wotmDemoteCapable()
{
    static const bool on = wotm_thin::envOn("WOTM_STREAMFIRST") && wotm_thin::envOn("WOTM_NETCLOCK") &&
                           !wotm_thin::envOn("WOTM_NETWATCH") && (!wotmThin() || wotmStreamFirst());
    return on;
}

namespace wotm_thin
{
static std::atomic<bool> g_promoted{false};

// State of drawing the server copy's stream frames: used by wotmThinWatch (a plain thin client, blocking) and by a stream-first
// joiner (wotmThinBegin/Step/End, non-blocking while its game restores and catches up hidden)
struct Watcher
{
    struct TurnedTo
    {
        uint32_t through;
        float az;
        uint32_t epoch;   // the copy's orbit set its angle afresh since (a restart, a cut): nothing to check against
    };
    unsigned shown = 0, bad = 0, nullFx = 0;
    unsigned byPhase[3] = {0, 0, 0};   // stream-first drawn frames by phase (0 waiting, 1 catchup, 2 holding)
    std::deque<TurnedTo> turnedTo;
    wotm::orbitturn::Report lastTurn{};   // the copy's last report of this seat with the orbit on (lastTurn.on 0: none)
    unsigned turnedFrames = 0, checked = 0, mathChecked = 0, echoed = 0;
    double aheadMax = 0, offSum = 0, offMax = 0, mathAzMax = 0, mathElevMax = 0;
    size_t sounds = 0;
    bool saidLayout = false;
    bool saidLevel = false;
    uint64_t wireAt = 0, unopenedAt = 0, recvAt = 0;
    double bytes = 0, playMs = 0;
    std::chrono::steady_clock::time_point startedAt{}, since{}, soundAt{};
    double fieldsDue = 0;
    int seat = -1;
    uint8_t drawnSeat = 0;
    uint32_t lastG = 0;   // guest g_frame of the last stream frame published (speed-up anchor at promotion)
    wotm_net::SceneGapWatch gap;
    wotm_net::ReconnectingLine reconnecting;   // the "Reconnecting" line and the watchdog hold while the drawing is away
    double lastFrameMs = -1, gapMaxMs = 0;   // the longest wait between two frames of drawing (the end's report)

    void start(bool stopSound)
    {
        *this = Watcher{};
        if (stopSound)
            wotmSoundStopAll();   // its own game's: from here it plays the copy's (wotmSoundFollow)
        wotmThinForget();
        wireAt = wotmNetSceneWireBytes();
        unopenedAt = wotmNetSceneUnopened();
        recvAt = wotmNetSceneFrames();
        startedAt = since = soundAt = std::chrono::steady_clock::now();
    }

    // One non-blocking iteration: samples due inputs, echoes presses, optionally steps sound, and draws one arrived scene frame.
    // `rdram` is non-null only when the game is stopped (updates g_frame for the watchdog); a running stream-first game owns rdram
    // and the sound engine (driveSound = false)
    bool step(uint8_t *rdram, bool driveSound)
    {
        // a spectator's keys (wotm_live::watchKeys): 1-8 a seat, Shift + 1-8 seats 9 to 16, 0 all (a thin player's frames are its own seat's)
        if (const int follow = std::clamp(wotm_live::localSeat(), 0, 4 + wotm::chasecam::kSeats - 1); follow != seat && !wotmThinPlaying())
            wotmNetSendSceneSeat(static_cast<uint8_t>(seat = follow));
        while (wotmThinSample())   // a thin player: its samples, one per frame the server seals (docs/ONLINE.md "Thin players")
        {
        }
        if (const uint16_t pressed = wotmThinPresses())
            echoed += echoPresses(pressed);
        if (driveSound)
        {
            fieldsDue = std::min(fieldsDue + msSince(soundAt) * 0.06, 12.0);
            soundAt = std::chrono::steady_clock::now();
            if (fieldsDue >= 1.0)
            {
                const unsigned fields = static_cast<unsigned>(fieldsDue);
                wotmSoundFrame(fields, true);
                fieldsDue -= fields;
            }
        }
        uint32_t frame = 0;
        std::vector<uint8_t> b;
        const double nowMs = msSince(startedAt);
        if (!wotmNetTakeScene(frame, b, drawnSeat))
        {
            sayReconnecting(gap.reconnecting(nowMs), rdram != nullptr);
            return false;
        }
        gap.frame(nowMs);
        if (lastFrameMs >= 0 && nowMs - lastFrameMs >= 1000.0)   // a wait a player sees (a copy that started again, a stage load)
            std::fprintf(stderr, "[thin] a frame after %.0f ms with none\n", nowMs - lastFrameMs);
        gapMaxMs = lastFrameMs < 0 ? gapMaxMs : std::max(gapMaxMs, nowMs - lastFrameMs);
        lastFrameMs = nowMs;
        sayReconnecting(false, rdram != nullptr);
        const auto t0 = std::chrono::steady_clock::now();
        wotm::Snapshot s;
        TextAndSound more;
        bool otherLayout = false, fxMissing = false;
        uint64_t level = 0;
        if (!play(b, s, more, &otherLayout, &fxMissing, &level))
        {
            ++bad;
            if (otherLayout && !saidLayout)
                std::fprintf(stderr, "[thin] the server's frames are in another build's layout: nothing to draw (reload the page)\n");
            saidLayout = saidLayout || otherLayout;
            return true;
        }
        // drawn against another level (other files, another level patch or arena): its nodes are not this client's to draw
        if (const uint64_t own = wotm_levelpatch::levelSignature(); level && own && level != own)
        {
            ++bad;
            if (!saidLevel)
                std::fprintf(stderr, "[thin] the server's level differs from this one's (signature %016llx, this one %016llx: its files or "
                             "level patch): nothing to draw\n", (unsigned long long)level, (unsigned long long)own);
            saidLevel = true;
            return true;
        }
        if (fxMissing)
            ++nullFx;
        // a thin player's own seat: its camera turned by the stick and mouse the copy has not run yet, and the HUD with it
        wotm::orbitturn::Ahead ahead;
        uint32_t through = 0;
        if (!more.turn.on)
            lastTurn.on = 0;
        // its own mouse turns its orbit camera (the seats of the game's players, the modern camera): the window captures the cursor while
        // asked, as the orbit asks on every frame of a fight in a game that runs (here the game is stopped), and its motion goes into the
        // samples (wotm_sync::sampleMouse). Not at the pause
        if (wotmThinPlaying() && drawnSeat < wotm::seats::envGamePlayers() && drawnSeat == wotm_live::localSeat() && !s.paused &&
            wotm::settings::on(wotm::settings::Camera))
            wotm::mouse::want();
        if (more.turn.on && s.cam.ok && !s.paused && wotmThinAhead(drawnSeat, more.turn, ahead, through))
        {
            wotm::orbitturn::Ahead ran;
            if (!lastTurn.on || lastTurn.epoch != more.turn.epoch)
                lastTurn = more.turn;
            else if (wotmThinBetween(drawnSeat, lastTurn, more.turn, ran))
            {
                if (ran.az != 0.f || ran.elev != lastTurn.elev)
                {
                    const double az = std::fabs(std::remainder(static_cast<double>(lastTurn.az + ran.az - more.turn.az), 2.0 * 3.14159265358979));
                    mathAzMax = std::max(mathAzMax, az * 57.29578);
                    mathElevMax = std::max(mathElevMax, std::fabs(static_cast<double>(ran.elev - more.turn.elev)) * 57.29578);
                    ++mathChecked;
                }
                lastTurn = more.turn;
            }
            while (!turnedTo.empty() && turnedTo.front().through < more.turn.mouseFrame)
                turnedTo.pop_front();
            if (!turnedTo.empty() && turnedTo.front().through == more.turn.mouseFrame && turnedTo.front().epoch == more.turn.epoch)
            {
                const double off = std::fabs(std::remainder(static_cast<double>(more.turn.az - turnedTo.front().az), 2.0 * 3.14159265358979)) * 57.29578;
                offSum += off, offMax = std::max(offMax, off), ++checked;
                turnedTo.pop_front();
            }
            if (wotm::orbitturn::turns(more.turn, ahead))
            {
                const wotm::GameCamera drawn = s.cam;
                s.cam = wotm::orbitturn::turned(drawn, more.turn, ahead);
                if (!s.fxCam.ok)
                    s.fxCam = drawn;   // the particle RAM was built with the copy's camera
                wotm_photo::followThinCamera(s, drawn);
                ++turnedFrames, aheadMax = std::max(aheadMax, std::fabs(static_cast<double>(ahead.az)) * 57.29578);
                if (ahead.az != 0.f && (turnedTo.empty() || turnedTo.back().through < through) && turnedTo.size() < 64u)
                    turnedTo.push_back({through, more.turn.az + ahead.az, more.turn.epoch});
            }
        }
        if (rdram)
            wotm::guestmem::put(rdram, wotm::sym::g_frame, s.g);
        wotm_live::setLiveText(std::move(more.text));
        if (driveSound)
            sounds = wotmSoundFollow(more.sound);
        playMs += msSince(t0);
        bytes += static_cast<double>(b.size());
        s.hostT = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();   // as wotm_live::hostNow
        lastG = s.g;
        {
            wotm_live::Capture &c = wotm_live::capture();
            std::lock_guard<std::mutex> lk(c.m);
            c.publish(std::move(s));
        }
        ++shown;
        if (!driveSound && shown == 1u)
            std::fprintf(stderr, "[thin] stream-first: first frame %u drawn (%.0f ms after first fight frame, seat %d)\n", frame, msSince(startedAt),
                         drawnSeat + 1);
        if (shown % 300u == 0u)
        {
            const double secs = msSince(since) / 1000.0;
            const uint64_t wire = wotmNetSceneWireBytes(), unopened = wotmNetSceneUnopened();
            const double wireKbit = wire >= wireAt ? static_cast<double>(wire - wireAt) * 8.0 / 1000.0 / secs : 0.0;
            std::fprintf(stderr, "[thin] frame %u: 300 frames drawn in %.1f s (%.1f a second), %.0f kbit/s on the wire (%.0f opened), play %.2f ms, "
                                 "%u refused, %llu that did not open, %zu of the copy's sounds playing, seat %d's view\n",
                         frame, secs, 300.0 / secs, wireKbit, bytes * 8.0 / 1000.0 / secs, playMs / 300.0, bad,
                         static_cast<unsigned long long>(unopened >= unopenedAt ? unopened - unopenedAt : 0u), sounds, drawnSeat + 1);
            if (turnedFrames)
                std::fprintf(stderr, "[thin] local camera: %u of those frames turned (up to %.1f degrees ahead of the copy's), %u checked against "
                                     "the copy's: %.2f degrees off on average, %.2f at most; its turn math, %u checked between the copy's "
                                     "frames: %.4f degrees of angle and %.4f of elevation off at most\n",
                             turnedFrames, aheadMax, checked, checked ? offSum / checked : 0.0, offMax, mathChecked, mathAzMax, mathElevMax);
            if (echoed)
                std::fprintf(stderr, "[thin] presses shown at once: %u\n", echoed);
            wireAt = wire, unopenedAt = unopened;
            since = std::chrono::steady_clock::now();
            bytes = playMs = 0;
            bad = 0;
            turnedFrames = checked = mathChecked = echoed = 0;
            aheadMax = offSum = offMax = mathAzMax = mathElevMax = 0;
        }
        return true;
    }

    // the server's drawing stopped (its copy left and another is starting, wotm_net::SceneGapWatch): the screen says so until the next
    // frame. `stopped`: this client's game is stopped (a plain thin client), so for the watchdog it waits on the network, not hangs
    void sayReconnecting(bool on, bool stopped) { apply(reconnecting.say(on, stopped)); }
    // the match is over, or the game took over (promotion): the line and the watchdog's hold go, and nothing says the drawing came back
    void endReconnecting() { apply(reconnecting.end()); }

    void apply(const wotm_net::ReconnectingLine::Change &c)
    {
        static constexpr char kReconnecting[] = "Reconnecting to the server's drawing";   // (no static object to outlive at exit)
        if (c.show)
            wotm_netstatus::setMessage(kReconnecting);
        if (c.hide)   // another line set since (a stream-first one, or why the match ended) stays
            wotm_netstatus::clearMessage(kReconnecting);
        if (c.hold || c.release)
            wotm_netstatus::g_waiting = c.hold;
        if (c.saidStopped)
            std::fprintf(stderr, "[thin] the server's drawing stopped: reconnecting\n");
        if (c.saidBack)
            std::fprintf(stderr, "[thin] the server's drawing is back\n");
    }
};

static Watcher g_streamWatcher;
static std::atomic<bool> g_streamStarted{false};
static int g_streamPhase = 0;   // 0 waiting, 1 catchup, 2 holding
} // namespace wotm_thin

bool wotmThinActive()
{
    return wotm_net::ThinMode::thinActive(wotmThin(), wotm_thin::g_streamStarted.load(std::memory_order_acquire),
                                          wotm_thin::g_promoted.load(std::memory_order_acquire));
}

bool wotmStreamFirstHidden()
{
    return wotm_net::ThinMode::streamFirstHidden(wotmStreamFirst() || wotmDemoteCapable(),
                                                 wotm_thin::g_streamStarted.load(std::memory_order_acquire),
                                                 wotm_thin::g_promoted.load(std::memory_order_acquire));
}

void wotmThinPhase(int phase)
{
    wotm_thin::g_streamPhase = phase;
}

void wotmThinBegin()
{
    wotm_live::clearSpeedup();
    wotm_thin::g_promoted.store(false, std::memory_order_release);
    wotm_thin::g_streamPhase = 0;
    std::fprintf(stderr, "[thin] stream-first: drawing the server's frames while the game catches up hidden\n");
    wotm_thin::g_streamWatcher.start(false);
    wotm_thin::g_streamStarted.store(true, std::memory_order_release);
}

bool wotmThinStep()
{
    if (!wotmStreamFirstHidden() || !wotmNetRunning())
        return false;
    const unsigned before = wotm_thin::g_streamWatcher.shown;
    const bool did = wotm_thin::g_streamWatcher.step(nullptr, false);
    if (wotm_thin::g_streamWatcher.shown > before && wotm_thin::g_streamPhase >= 0 && wotm_thin::g_streamPhase < 3)
        ++wotm_thin::g_streamWatcher.byPhase[wotm_thin::g_streamPhase];
    return did;
}

unsigned wotmThinEnd()
{
    wotm_thin::g_streamStarted.store(false, std::memory_order_release);
    wotm_thin::g_streamWatcher.endReconnecting();
    wotm_live::startSpeedup(wotm_thin::g_streamWatcher.shown > 0u, wotm_thin::g_streamWatcher.lastG);
    wotm_thin::g_promoted.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(wotm_thin::g_echoM);
        wotm_thin::g_echo.clear();
    }
    wotmThinForget();
    const unsigned drawn = wotm_thin::g_streamWatcher.shown;
    const uint64_t recv = wotmNetSceneFrames();
    const uint64_t recvDelta = recv >= wotm_thin::g_streamWatcher.recvAt ? recv - wotm_thin::g_streamWatcher.recvAt : 0u;
    const uint64_t unopened = wotmNetSceneUnopened();
    const uint64_t unopenedDelta = unopened >= wotm_thin::g_streamWatcher.unopenedAt ? unopened - wotm_thin::g_streamWatcher.unopenedAt : 0u;
    std::fprintf(stderr, "[thin] stream-first: switching to the game after %u stream frame(s) drawn (wait %u, catchup %u, hold %u; %llu received, %llu unopened, null_fx=%u)\n",
                 drawn, wotm_thin::g_streamWatcher.byPhase[0], wotm_thin::g_streamWatcher.byPhase[1], wotm_thin::g_streamWatcher.byPhase[2],
                 static_cast<unsigned long long>(recvDelta), static_cast<unsigned long long>(unopenedDelta), wotm_thin::g_streamWatcher.nullFx);
    return drawn;
}

bool wotmThinWaitFor(uint8_t *rdram, double maxMs)
{
    wotm_live::clearSpeedup();
    if (!wotmNetRunning())
        return false;
    if (!wotm_thin::g_streamStarted.load(std::memory_order_acquire))
        wotmThinBegin();
    const uint32_t savedGFrame = rdram ? wotm::Ram{rdram, PS2_RAM_SIZE}.u32(wotm::sym::g_frame) : 0u;
    const wotm::rollback::Piece sndPiece = wotmSoundRollbackPiece();
    std::vector<uint8_t> sndBuf;
    std::vector<wotm::rollback::Blob> sndBlobs;
    wotm::rollback::Writer sndSaved{sndBuf, sndBlobs};
    sndPiece.save(sndSaved);
    wotmSoundStopAll();
    wotm_thin::g_streamWatcher.soundAt = std::chrono::steady_clock::now();
    wotm_thin::g_streamWatcher.fieldsDue = 0;
    const auto waitStart = std::chrono::steady_clock::now();
    const unsigned shownBefore = wotm_thin::g_streamWatcher.shown;
    while (wotmNetRunning() && wotm_thin::msSince(waitStart) < maxMs)
        if (!wotm_thin::g_streamWatcher.step(rdram, true))
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const unsigned drawnInWait = wotm_thin::g_streamWatcher.shown - shownBefore;
    const double secs = wotm_thin::msSince(waitStart) / 1000.0;
    std::fprintf(stderr, "[thin] stream-first: paused stream window finished (%u frame(s) drawn in %.1f s, %.1f frames/s, null_fx=%u)\n",
                 drawnInWait, secs, secs > 0.0 ? drawnInWait / secs : 0.0, wotm_thin::g_streamWatcher.nullFx);
    wotmSoundFollow(wotm::soundstream::State{});   // release follower handles before restoring deterministic game sound state
    wotm::rollback::Reader sndReader{sndBuf.data(), sndBuf.data() + sndBuf.size(), sndBlobs};
    sndPiece.load(sndReader);
    if (rdram)
        wotm::guestmem::put(rdram, wotm::sym::g_frame, savedGFrame);
    if (!wotmNetRunning())
    {
        wotm_thin::g_streamStarted.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void wotmThinStay(uint8_t *rdram)
{
    wotm_live::clearSpeedup();
    if (!wotmNetRunning())
        return;
    if (!wotm_thin::g_streamStarted.load(std::memory_order_acquire))
        wotmThinBegin();
    wotmSoundStopAll();
    wotm_thin::g_streamWatcher.soundAt = std::chrono::steady_clock::now();
    wotm_thin::g_streamWatcher.fieldsDue = 0;
    while (wotmNetRunning())
        if (!wotm_thin::g_streamWatcher.step(rdram, true))
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    wotm_thin::g_streamStarted.store(false, std::memory_order_release);
    wotm_thin::g_streamWatcher.endReconnecting();
    std::fprintf(stderr, "[thin] the match ended after %u frame(s) drawn (the longest wait for one %.0f ms)\n", wotm_thin::g_streamWatcher.shown,
                 wotm_thin::g_streamWatcher.gapMaxMs);
}

// `rdram`: the game's RAM, frozen from here but for the frame counter (g_frame), set to each drawn frame's: the runtime's watchdog reads
// it to tell a stuck game from a running one
void wotmThinWatch(uint8_t *rdram)
{
    if (!wotmNetRunning())   // the match is over (or never ran): the game goes on as a plain spectator's would
        return;
    std::fprintf(stderr, "[thin] the fight's level is loaded: drawing the server's frames from here, with no game\n");
    wotm_thin::Watcher w;
    w.start(true);
    while (wotmNetRunning())
        if (!w.step(rdram, true))
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    w.endReconnecting();
    std::fprintf(stderr, "[thin] the match ended after %u frame(s) drawn (the longest wait for one %.0f ms)\n", w.shown, w.gapMaxMs);
}
