// ABOUTME: Pad presses during an online wait: the game thread polls this PC's pad while it waits for the network, and the per-frame
// ABOUTME: samples it sends carry the presses it found, one per sample and in order. Pure; tested in native/tests.
#pragma once

#include <cstdint>
#include <deque>

namespace wotm::keylatch
{
// Online, the game samples this PC's pad once per frame (wotm_sync.inc sampleInputs) and may then wait a second or more for the other
// players' inputs. A tap that goes down and up inside that wait was never sampled: a menu press or an attack lost. netWaitFrame polls
// the pad during the wait (poll) and each sample (sample) delivers the oldest press no sample has carried yet, then a sample without it,
// so two taps of one button stay two presses and the order of different buttons holds. A press waiting its turn is kept out of the
// samples before it; a button still held when its press is delivered goes on as the live state (no made-up release). Buttons are
// active low, as the pad sends them. Game thread only.
class Taps
{
public:
    static constexpr double kMaxAgeMs = 3000.0;   // longer than the network waits a match lives through; older presses are dropped
    static constexpr size_t kMaxTaps = 8;

    // the pad during a network wait
    void poll(uint16_t btns, double nowMs) { note(btns, nowMs); }

    // the frame's sample: `btns` as the pad has them now, returned as the sample to send
    uint16_t sample(uint16_t btns, double nowMs)
    {
        note(btns, nowMs);
        const uint16_t live = static_cast<uint16_t>(~btns);
        if (release_)   // the sample after a delivered press goes without it
        {
            const uint16_t out = static_cast<uint16_t>(btns | release_ | waiting());
            release_ = 0;
            return out;
        }
        if (taps_.empty())
            return btns;
        const uint16_t press = taps_.front().buttons;
        taps_.pop_front();
        const uint16_t later = waiting();
        // a press whose button is still held, with no later press of it queued, goes on as the live hold
        release_ = static_cast<uint16_t>(press & ~(live & ~later));
        return static_cast<uint16_t>((btns | later) & ~press);
    }

    // a new match: nothing queued, nothing held
    void clear()
    {
        taps_.clear();
        held_ = 0;
        release_ = 0;
    }

private:
    struct Tap
    {
        uint16_t buttons;   // active high: the buttons that went down
        double atMs;
    };

    // records the buttons that went down since the last poll or sample, after dropping presses too old to deliver
    void note(uint16_t btns, double nowMs)
    {
        while (!taps_.empty() && nowMs - taps_.front().atMs > kMaxAgeMs)
            taps_.pop_front();
        const uint16_t live = static_cast<uint16_t>(~btns);
        const uint16_t down = static_cast<uint16_t>(live & ~held_);
        held_ = live;
        if (down && taps_.size() < kMaxTaps)
            taps_.push_back({down, nowMs});
    }

    // the buttons of the presses still queued (active high)
    uint16_t waiting() const
    {
        uint16_t b = 0;
        for (const Tap &t : taps_)
            b |= t.buttons;
        return b;
    }

    std::deque<Tap> taps_;
    uint16_t held_ = 0;      // active high: the buttons down at the last poll or sample
    uint16_t release_ = 0;   // active high: buttons the next sample shows released
};
}
