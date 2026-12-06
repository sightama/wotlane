// ABOUTME: Thin spectators' sound (docs/ONLINE.md "Thin spectators"): what the copy's game has playing (State), kept from its snd_* calls
// ABOUTME: (Tracker), and a thin spectator's engine brought to it frame by frame (Follower): sounds started, changed and stopped by handle.
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <type_traits>
#include <vector>

#include "wotm_scenestream.hpp"

namespace wotm::soundstream
{
    constexpr int kGroups = 32;   // the engine's sound groups (master volume and pause are per group)

    // A sound or a stream the copy's game has playing
    struct Live
    {
        uint32_t handle = 0;   // the copy's
        uint8_t kind = 0;      // 1 a bank's sound, 2 a stream
        uint32_t lsn = 0;      // its bank's first sector (a sound) or the stream's
        int32_t sound = 0;     // the sound in the bank, or the stream's group
        int32_t vol = 0, pan = 0, pm = 0, pb = 0;
        bool paused = false;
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
        uint32_t pausedGroups = 0;
        bool mono = false;
        State() { std::fill(std::begin(master), std::end(master), -1); }
    };
    inline bool operator==(const State &a, const State &b)
    {
        return a.live == b.live && std::equal(std::begin(a.master), std::end(a.master), std::begin(b.master)) &&
               a.pausedGroups == b.pausedGroups && a.mono == b.mono;
    }

    template <class S, class T> using IfIs = std::enable_if_t<std::is_same_v<std::remove_const_t<S>, T>>;
    template <class A, class S> IfIs<S, Live> io(A &a, S &s)
    {
        a(s.handle), a(s.kind);
        if constexpr (scenestream::kReading<A>)
            if (s.kind != 1 && s.kind != 2)
                a.fail();
        a(s.lsn), a(s.sound), a(s.vol), a(s.pan), a(s.pm), a(s.pb), a(s.paused);
    }
    template <class A, class S> IfIs<S, State> io(A &a, S &s) { a(s.live), a(s.master), a(s.pausedGroups), a(s.mono); }

    // The copy: what its game has playing, from the calls its game makes (wotm_snd.inc's hooks) and what has ended since (prune)
    class Tracker
    {
    public:
        void play(uint32_t h, uint32_t bankLsn, int sound, int32_t vol, int32_t pan, int32_t pm, int32_t pb)
        {
            if (h)
                add({h, 1, bankLsn, sound, vol, pan, pm, pb, false});
        }
        void stream(uint32_t h, uint32_t lsn, int32_t vol, int32_t pan, int group)
        {
            if (h)
                add({h, 2, lsn, group, vol, pan, 0, 0, false});
        }
        void stop(uint32_t h) { drop([&](const Live &l) { return l.handle == h; }); }
        void stopAll() { s_.live.clear(); }
        void stopAllStreams() { drop([](const Live &l) { return l.kind == 2; }); }
        void pause(uint32_t h, bool p)
        {
            if (Live *l = find(h))
                l->paused = p;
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
            if (mask & 1)
                l->vol = vol;
            if (mask & 4)
                l->pan = pan;
            if (mask & 8)
                l->pm = pm;
            if (mask & 0x10)
                l->pb = pb;
        }
        void master(int group, int32_t vol)
        {
            if (group >= 0 && group < kGroups)
                s_.master[group] = vol;
        }
        void mono(bool m) { s_.mono = m; }
        void pauseGroups(uint32_t mask, bool p) { s_.pausedGroups = p ? s_.pausedGroups | mask : s_.pausedGroups & ~mask; }
        // drops what is no longer playing (`playing(handle)`: a sound that ended by itself)
        template <class Playing> void prune(Playing playing)
        {
            drop([&](const Live &l) { return !playing(l.handle); });
        }
        const State &state() const { return s_; }

    private:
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

    // A thin spectator: its engine brought to the copy's sounds, a frame at a time. A sound that appears starts (its bank found by sector,
    // or loaded), one that changed is set, one that is gone stops. A stream that started before this spectator came starts from its
    // beginning. `E` is the engine (wotm::snd::Engine, or a test's)
    class Follower
    {
    public:
        template <class E> void follow(E &e, const State &s)
        {
            for (int g = 0; g < kGroups; ++g)
                if (s.master[g] >= 0 && s.master[g] != was_.master[g])
                    e.setMasterVolume(g, s.master[g]);
            if (const uint32_t now = s.pausedGroups & ~was_.pausedGroups)
                e.pauseGroups(now, true);
            if (const uint32_t again = was_.pausedGroups & ~s.pausedGroups)
                e.pauseGroups(again, false);
            if (s.mono != was_.mono)
                e.setMono(s.mono);
            std::set<uint32_t> seen;
            for (const Live &l : s.live)
            {
                seen.insert(l.handle);
                auto it = mine_.find(l.handle);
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
            std::copy(std::begin(s.master), std::end(s.master), std::begin(was_.master));
            was_.pausedGroups = s.pausedGroups, was_.mono = s.mono;
        }
        size_t playing() const { return mine_.size(); }   // the copy's sounds this engine plays

    private:
        template <class E> void start(E &e, const Live &l)
        {
            uint32_t h = 0;
            if (l.kind == 1)
            {
                uint32_t bank = e.bankByLsn(l.lsn);
                if (!bank && !failed_.count(l.lsn))
                    bank = e.loadBank(l.lsn, 0);
                if (!bank)
                {
                    failed_.insert(l.lsn);   // not asked again every frame
                    return;
                }
                h = e.play(bank, l.sound, l.vol, l.pan, l.pm, l.pb);
            }
            else if (l.kind == 2)
                h = e.playStream(l.lsn, l.vol, l.pan, l.sound);
            if (!h)
                return;   // the engine is full: it is asked again next frame
            if (l.paused)
                e.pause(h, true);
            mine_[l.handle] = {h, l};
        }
        struct Mine
        {
            uint32_t handle;   // this engine's
            Live was;          // as the copy had it last
        };
        std::map<uint32_t, Mine> mine_;   // by the copy's handle
        std::set<uint32_t> failed_;       // bank sectors that did not load
        State was_;
    };
}
