// ABOUTME: Thin spectators' sound (docs/ONLINE.md "Thin spectators"): what the copy's game has playing (State), kept from its snd_* calls
// ABOUTME: (Tracker), and a thin spectator's engine brought to it frame by frame (Follower): sounds started, changed and stopped by handle.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <type_traits>
#include <vector>

#include "wotm_scenestream.hpp"
#include "wotm_snd.hpp"   // the engine's volume and pan conventions (kVolumeDontChange, kPanReset, kPanDontChange)

namespace wotm::soundstream
{
    constexpr int kGroups = 32;   // the engine's sound groups (master volume is per group)
    // what a sound's volume, pan and pitch can be in a frame: the game's are well inside, and the engine's sums cannot overflow
    constexpr int32_t kValueMin = -0x8000, kValueMax = 0x7FFF;

    // Where the game placed a sound: the world position and the near and far distances it gave calcDualMonoMixVolPan for the volume and
    // pan it played the sound with (LastPlace pairs them). Kept on the copy only: a frame carries the values mixed for its seat (placedFor)
    struct Place
    {
        bool on = false;
        float pos[3] = {};
        int32_t minDist = 0, maxDist = 0;
    };

    // The copy pairs the game's sound calls with the placement computed just before them: calcDualMonoMixVolPan returns a volume and pan,
    // and the snd_Play* or snd_SetSoundParams calls after it that pass both on unchanged play the placed sound (one placement can serve
    // several: a stomp plays two). The first call that does not pass it on ends it (a HUD chime later in the frame at full volume in the
    // middle is no monster's), as does a new frame. A volume of 0 is out of earshot and places nothing
    class LastPlace
    {
    public:
        void computed(const Place &p, int32_t vol, int32_t pan) { p_ = p, vol_ = vol, pan_ = pan, on_ = vol > 0; }
        bool take(int32_t vol, int32_t pan, Place &out)
        {
            if (!on_ || vol != vol_ || pan != pan_)
                return on_ = false;
            out = p_;
            out.on = true;
            return true;
        }
        void newFrame() { on_ = false; }

    private:
        Place p_;
        int32_t vol_ = 0, pan_ = 0;
        bool on_ = false;
    };

    // A sound or a stream the copy's game has playing, its values as the engine applied them (play or playStream starts it so again)
    struct Live
    {
        uint32_t handle = 0;   // the copy's
        uint8_t kind = 0;      // 1 a bank's sound, 2 a stream
        uint32_t lsn = 0;      // its bank's first sector (a sound) or the stream's
        int32_t sound = 0;     // the sound in the bank, or the stream's group
        int32_t vol = 0, pan = 0, pm = 0, pb = 0;
        bool paused = false;
        Place place;           // not in a frame (io below)
    };
    inline bool operator==(const Live &a, const Live &b)
    {
        return a.handle == b.handle && a.kind == b.kind && a.lsn == b.lsn && a.sound == b.sound && a.vol == b.vol && a.pan == b.pan &&
               a.pm == b.pm && a.pb == b.pb && a.paused == b.paused;
    }

    // What the copy's game has playing in a frame, and what it set for every sound
    struct State
    {
        std::vector<Live> live;   // in the order they started
        int32_t master[kGroups];  // the master volume the game set per group (0x400 = full; -1 = it set none)
        bool mono = false;
        State() { std::fill(std::begin(master), std::end(master), -1); }
    };
    inline bool operator==(const State &a, const State &b)
    {
        return a.live == b.live && std::equal(std::begin(a.master), std::end(a.master), std::begin(b.master)) && a.mono == b.mono;
    }

    template <class S, class T> using IfIs = std::enable_if_t<std::is_same_v<std::remove_const_t<S>, T>>;
    // read back, a sound is refused unless it is a sound or a stream, a stream's group is a group, and its values are in range
    template <class A, class S> IfIs<S, Live> io(A &a, S &s)
    {
        a(s.handle), a(s.kind), a(s.lsn), a(s.sound), a(s.vol), a(s.pan), a(s.pm), a(s.pb), a(s.paused);
        if constexpr (scenestream::kReading<A>)
        {
            const bool values = std::min({s.vol, s.pan, s.pm, s.pb}) >= kValueMin && std::max({s.vol, s.pan, s.pm, s.pb}) <= kValueMax;
            if ((s.kind != 1 && s.kind != 2) || s.sound < 0 || (s.kind == 1 ? s.sound > 0xFFFF : s.sound >= kGroups) || !values)
                a.fail();
        }
    }
    template <class A, class S> IfIs<S, State> io(A &a, S &s) { a(s.live), a(s.master), a(s.mono); }

    // The copy: what its game has playing, from the calls its game makes (wotm_snd.inc's hooks) and what has ended since (prune). Values
    // are kept as the engine applies them (a volume "unchanged" keeps the one before, a negative one is on 0..127), so a spectator that
    // starts a sound late starts it as it plays now
    class Tracker
    {
    public:
        void play(uint32_t h, uint32_t bankLsn, int sound, int32_t vol, int32_t pan, int32_t pm, int32_t pb)
        {
            if (h)
                add({h, 1, bankLsn, sound, clamp(vol == snd::kVolumeDontChange ? 0x400 : vol),
                     clamp(pan == snd::kPanDontChange ? snd::kPanReset : pan), clamp(pm), clamp(pb), false});
        }
        void stream(uint32_t h, uint32_t lsn, int32_t vol, int32_t pan, int group)
        {
            if (h)
                add({h, 2, lsn, group, clamp(vol), clamp(pan), 0, 0, false});
        }
        void stop(uint32_t h) { drop([&](const Live &l) { return l.handle == h; }); }
        void stopAll() { s_.live.clear(); }
        void stopAllStreams() { drop([](const Live &l) { return l.kind == 2; }); }
        void pause(uint32_t h, bool p)
        {
            if (Live *l = find(h))
                l->paused = p;
        }
        // after a group was paused or continued: each sound's pause as the engine has it now (`paused(handle)`)
        template <class Paused> void refreshPaused(Paused paused)
        {
            for (Live &l : s_.live)
                l.paused = paused(l.handle);
        }
        void volPan(uint32_t h, int32_t vol, int32_t pan) { params(h, 5, vol, pan, 0, 0); }
        void pMod(uint32_t h, int32_t pm) { params(h, 8, 0, 0, pm, 0); }
        void pBend(uint32_t h, int32_t pb) { params(h, 0x10, 0, 0, 0, pb); }
        // snd_SetSoundParams: mask 1 = volume, 4 = pan, 8 = pitch mod, 0x10 = pitch bend
        void params(uint32_t h, uint32_t mask, int32_t vol, int32_t pan, int32_t pm, int32_t pb)
        {
            Live *l = find(h);
            if (!l)
                return;
            if ((mask & 1) && vol != snd::kVolumeDontChange)
                l->vol = clamp(vol >= 0 ? vol : -1024 * vol / 127);
            if ((mask & 4) && pan != snd::kPanDontChange)
                l->pan = pan == snd::kPanReset && l->kind == 2 ? 0 : clamp(pan);   // a stream's reset pan is the middle
            if (mask & 8)
                l->pm = clamp(pm);
            if (mask & 0x10)
                l->pb = clamp(pb);
        }
        void master(int group, int32_t vol)
        {
            if (group >= 0 && group < kGroups)
                s_.master[group] = std::clamp<int32_t>(vol, 0, 0x400);
        }
        void mono(bool m) { s_.mono = m; }
        // the game placed sound `h` (a call paired with its placement: LastPlace); it stays placed until the handle starts again
        void place(uint32_t h, const Place &p)
        {
            if (Live *l = find(h))
                l->place = p;
        }
        // a call set sound `h`'s volume or pan: placed when it passes on the placement computed before it (`last`), else not placed (a
        // volume the game scaled after placing it: a fade, which only the copy's mix keeps)
        void placeBy(uint32_t h, int32_t vol, int32_t pan, LastPlace &last)
        {
            Place p;
            last.take(vol, pan, p);
            place(h, p);
        }
        // drops what is no longer playing (`playing(handle)`: a sound that ended by itself)
        template <class Playing> void prune(Playing playing)
        {
            drop([&](const Live &l) { return !playing(l.handle); });
        }
        const State &state() const { return s_; }

    private:
        static int32_t clamp(int32_t v) { return std::clamp(v, kValueMin, kValueMax); }
        void add(const Live &l)
        {
            stop(l.handle);
            s_.live.push_back(l);
        }
        Live *find(uint32_t h)
        {
            for (Live &l : s_.live)
                if (l.handle == h)
                    return &l;
            return nullptr;
        }
        template <class Gone> void drop(Gone gone) { s_.live.erase(std::remove_if(s_.live.begin(), s_.live.end(), gone), s_.live.end()); }
        State s_;
    };

    // One listener as the game hears with a single player (calcDualMonoMixVolPan with one monster): the volume by the distance from its
    // ears (the camera's position, or the monster's with gUseEarsOnMonster), the pan by its monster's position and heading (_cs::rot.z)
    struct Listener
    {
        bool ok = false;   // the seat has a camera and a monster: else its frame keeps the copy's mix
        float ears[3] = {}, at[3] = {};
        float heading = 0.f;
    };
    inline bool finite3(const float v[3]) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
    // calculateRangedVolume: full (0x400) within nearDist, none past farDist, linear between, by mathfManhatDist (largest + 11/32 middle
    // + 1/4 smallest component of b - a), in the game's float steps
    // (the game divides by zero with near equal to far, and a position that is no number has no distance: none, or full within near)
    inline int32_t rangedVolume(const float a[3], const float b[3], int nearDist, int farDist)
    {
        if (!finite3(a) || !finite3(b))
            return 0;
        float hi = std::fabs(b[0] - a[0]), mid = std::fabs(b[1] - a[1]), lo = std::fabs(b[2] - a[2]);
        if (hi < mid)
            std::swap(hi, mid);
        if (hi < lo)
            std::swap(hi, lo);
        if (mid < lo)
            std::swap(mid, lo);
        const float d = hi + mid * 0.34375f + lo * 0.25f;
        if (d < static_cast<float>(nearDist))
            return 0x400;
        if (static_cast<float>(farDist) < d || farDist <= nearDist)
            return 0;
        return static_cast<int32_t>((static_cast<float>(farDist) - d) / static_cast<float>(farDist - nearDist) * 1024.0f);
    }
    // calculatePanAngle: the sound at `src` heard from `listener` facing `heading` (radians), in degrees clockwise from straight ahead
    // (the game gives 360 for straight ahead and 0 for a sound on the listener). A heading of several turns counts its last one (the game's
    // stays within one); a heading or position that is no number gives the middle
    inline int32_t panAngle(float heading, const float listener[3], const float src[3])
    {
        if (!std::isfinite(heading) || !finite3(listener) || !finite3(src))
            return 0;
        float h = std::fmod(heading * 57.29578f, 360.0f);
        if (h < 0.0f)
            h += 360.0f;
        const float dx = src[0] - listener[0], dy = src[1] - listener[1];
        float a = std::atan2(std::fabs(dx), std::fabs(dy)) * 57.29578f;
        if (dx == 0.0f && dy == 0.0f)
            return 0;
        if (dx <= 0.0f && 0.0f <= dy)
            a = 360.0f - a;
        else if (0.0f <= dx && dy <= 0.0f)
            a = 180.0f - a;
        else if (dx <= 0.0f && dy <= 0.0f)
            a += 180.0f;
        a -= h;
        if (a < 0.0f)
            a += 360.0f;
        return static_cast<int32_t>(a);
    }
    // A sound this close to the listener's monster on the ground plane is its own (a roar, a step): the game places it exactly where the
    // monster is (pan 0, the middle), and the frame moves the monster a few units before its listener is read
    constexpr float kOnListener = 32.f;
    // What the copy has playing as `l` hears it: every placed sound's volume and pan mixed again for that listener; the others (music,
    // the HUD's, a sound the game scaled after placing it) as the copy plays them
    // (a listener that is not `ok` hears the copy's mix; the values stay in range: volume 0 to 0x400, pan 0 to 360)
    inline State placedFor(const State &s, const Listener &l)
    {
        State out = s;
        if (!l.ok)
            return out;
        for (Live &v : out.live)
            if (v.place.on)
            {
                const float dx = v.place.pos[0] - l.at[0], dy = v.place.pos[1] - l.at[1];
                v.vol = std::clamp<int32_t>(rangedVolume(l.ears, v.place.pos, v.place.minDist, v.place.maxDist), 0, 0x400);
                v.pan = dx * dx + dy * dy < kOnListener * kOnListener ? 0 : std::clamp<int32_t>(panAngle(l.heading, l.at, v.place.pos), 0, 360);
            }
        return out;
    }

    // A thin spectator: its engine brought to the copy's sounds, a frame at a time. A sound that appears starts (its bank found by sector,
    // or loaded), one that changed is set, one that is gone stops; a handle the copy gave to another sound starts that one. A stream that
    // started before this spectator came starts from its beginning. A bank or a stream that did not load is asked again kRetryFrames
    // frames later; a sound the engine had no room for, the next frame. `E` is the engine (wotm::snd::Engine, or a test's)
    class Follower
    {
    public:
        static constexpr unsigned kRetryFrames = 150;   // 5 s of frames at 30 a second

        template <class E> void follow(E &e, const State &s)
        {
            ++frame_;
            for (int g = 0; g < kGroups; ++g)
                if (s.master[g] >= 0 && s.master[g] != master_[g])
                    e.setMasterVolume(g, s.master[g]);
            if (s.mono != mono_)
                e.setMono(s.mono);
            std::set<uint32_t> seen;
            for (const Live &l : s.live)
            {
                seen.insert(l.handle);
                auto it = mine_.find(l.handle);
                if (it != mine_.end() && (it->second.was.kind != l.kind || it->second.was.lsn != l.lsn || it->second.was.sound != l.sound))
                {
                    e.stop(it->second.handle);
                    mine_.erase(it);
                    it = mine_.end();
                }
                if (it == mine_.end())
                {
                    start(e, l);
                    continue;
                }
                Live &was = it->second.was;
                if (l.vol != was.vol || l.pan != was.pan || l.pm != was.pm || l.pb != was.pb)
                    e.setParams(it->second.handle, 0x1D, l.vol, l.pan, l.pm, l.pb);
                if (l.paused != was.paused)
                    e.pause(it->second.handle, l.paused);
                was = l;
            }
            for (auto it = mine_.begin(); it != mine_.end();)
                if (seen.count(it->first))
                    ++it;
                else
                {
                    e.stop(it->second.handle);
                    it = mine_.erase(it);
                }
            std::copy(std::begin(s.master), std::end(s.master), std::begin(master_));
            mono_ = s.mono;
        }
        size_t playing() const { return mine_.size(); }   // the copy's sounds this engine plays

    private:
        template <class E> void start(E &e, const Live &l)
        {
            const uint64_t sector = (uint64_t(l.kind) << 32) | l.lsn;
            if (auto f = failed_.find(sector); f != failed_.end())
            {
                if (frame_ < f->second)
                    return;
                failed_.erase(f);
            }
            uint32_t h = 0;
            if (l.kind == 1)
            {
                uint32_t bank = e.bankByLsn(l.lsn);
                if (!bank)
                    bank = e.loadBank(l.lsn, 0);
                if (!bank)
                    return void(failed_[sector] = frame_ + kRetryFrames);
                h = e.play(bank, l.sound, l.vol, l.pan, l.pm, l.pb);   // 0: the engine is full, asked again next frame
            }
            else if (!(h = e.playStream(l.lsn, l.vol, l.pan, l.sound)))
                return void(failed_[sector] = frame_ + kRetryFrames);
            if (!h)
                return;
            if (l.paused)
                e.pause(h, true);
            mine_[l.handle] = {h, l};
        }
        struct Mine
        {
            uint32_t handle;   // this engine's
            Live was;          // as the copy had it last
        };
        std::map<uint32_t, Mine> mine_;            // by the copy's handle
        std::map<uint64_t, unsigned> failed_;      // a bank's or a stream's sector (kind << 32) that did not load: the frame to ask again
        unsigned frame_ = 0;
        int32_t master_[kGroups] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
        bool mono_ = false;
    };
}
