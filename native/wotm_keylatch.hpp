// ABOUTME: Key taps between two pad reads: the window thread notes the keyboard's buttons on every present, and the next read of the
// ABOUTME: keyboard player's pad (wotm_pad.inc keyboard) gets any it missed once. Pure; tested in native/tests.
#pragma once

#include <atomic>
#include <cstdint>

namespace wotm::keylatch
{
// The game reads the pad only when it computes a frame. In an online match it can wait for the network for a second or more, and a
// tap that goes down and up inside that wait was never read: a menu press or an attack lost. The presents keep running meanwhile
// (window thread), so what they saw held reaches the next read.
class Taps
{
public:
    // window thread, every present: the PS2 buttons the keyboard holds right now (active high: a set bit is a held button)
    void saw(uint16_t held) { seen_.fetch_or(held, std::memory_order_relaxed); }
    // the keyboard player's pad read: `btns` (active low, as the pad sends them) with every button seen since the last read pressed
    uint16_t apply(uint16_t btns) { return static_cast<uint16_t>(btns & ~seen_.exchange(0, std::memory_order_relaxed)); }

private:
    std::atomic<uint16_t> seen_{0};
};
}
