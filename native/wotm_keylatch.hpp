// ABOUTME: Key taps between two pad reads: the window thread notes the keyboard's buttons on every present, and the reads of the
// ABOUTME: keyboard player's pad (wotm_pad.inc keyboard) get the presses they missed, one per read and in order. Pure; tested in native/tests.
#pragma once

#include <cstdint>
#include <deque>
#include <mutex>

namespace wotm::keylatch
{
// The game reads the pad only when it computes a frame. In an online match it can wait for the network for a second or more, and a
// tap that goes down and up inside that wait was never read: a menu press or an attack lost. The presents keep running meanwhile
// (window thread), so each key press they saw reaches a later read: one press per read, each followed by a read without it, so two
// taps of the same key stay two presses and their order holds.
class Taps
{
public:
    static constexpr double kMaxAgeMs = 3000.0;   // longer than the network waits a match lives through; older taps are dropped
    static constexpr size_t kMaxTaps = 8;

    // window thread, every present: the PS2 buttons the keyboard holds right now (active high: a set bit is a held button)
    void saw(uint16_t held, double nowMs)
    {
        std::lock_guard<std::mutex> lk(m_);
        const uint16_t pressed = static_cast<uint16_t>(held & ~held_);
        held_ = held;
        if (pressed && taps_.size() < kMaxTaps)
            taps_.push_back({pressed, nowMs});
    }

    // a read of the keyboard player's pad: `btns` (active low, the keys held now) with the oldest press no read has seen yet
    uint16_t apply(uint16_t btns, double nowMs)
    {
        std::lock_guard<std::mutex> lk(m_);
        if (gap_)   // the read after a delivered press goes without it: the game sees it go up
        {
            gap_ = false;
            return btns;
        }
        while (!taps_.empty() && nowMs - taps_.front().atMs > kMaxAgeMs)
            taps_.pop_front();
        if (taps_.empty())
            return btns;
        const uint16_t missed = static_cast<uint16_t>(taps_.front().buttons & btns);   // pressed then, and not held now
        taps_.pop_front();
        if (!missed)
            return btns;   // still held: this read sees it as it is
        gap_ = true;
        return static_cast<uint16_t>(btns & ~missed);
    }

private:
    struct Tap
    {
        uint16_t buttons;
        double atMs;
    };
    std::mutex m_;
    std::deque<Tap> taps_;
    uint16_t held_ = 0;
    bool gap_ = false;
};
}
