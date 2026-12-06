// ABOUTME: Pad presses during an online wait: the game thread polls this PC's pad while it waits for the network, and the per-frame
// ABOUTME: samples it sends carry the presses it found, one per sample and in order. Pure; tested in native/tests.
#pragma once

#include <atomic>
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
        releasedInWait_ = static_cast<uint16_t>(shown_ & ~held_);   // shown by the last sample, seen let go by a poll since
        note(btns, nowMs);
        pressAt_ = 0.0;
        live_ = false;
        const uint16_t out = next(btns, nowMs);
        shown_ = static_cast<uint16_t>(~out);
        return out;
    }

    // when the press the last sample delivered was first seen (the latency stats' start) if it waited in the queue; 0 for a press seen
    // and delivered by the same sample (a live one: the page's own press time counts) or none
    double pressAt() const { return pressAt_; }
    // the last sample was the live pad: nothing late shaped it (no late press, release or held-back press), so the page's own press
    // time is the one for the latency stats
    bool live() const { return live_; }

    // a menu that reads the devices itself took the presses: the queue goes, what is held stays held (no new press from it)
    void drop()
    {
        taps_.clear();
        release_ = 0;
    }

    // a new match: nothing queued, nothing held
    void clear()
    {
        drop();
        held_ = 0;
        shown_ = 0;
        pressAt_ = 0.0;
        live_ = true;
    }

private:
    struct Tap
    {
        uint16_t buttons;   // active high: the buttons that went down
        double atMs;
    };

    uint16_t next(uint16_t btns, double nowMs)
    {
        const uint16_t live = static_cast<uint16_t>(~btns);
        if (release_)   // the sample after a delivered press goes without it
        {
            const uint16_t out = static_cast<uint16_t>(btns | release_ | waiting());
            release_ = 0;
            return out;
        }
        if (taps_.empty())
        {
            live_ = true;
            return btns;
        }
        // its button was down in the last sample, or a button the last sample showed down was let go during a wait (the press waited in
        // the queue, or a poll saw the release): a sample without them first. The game's menus take one press per player until a frame
        // with no button down (inputGetInput's latch, cleared by inputUpdate), so a press that follows another with no such frame
        // between is not seen (#334). A roll from one button to another within one sample, with no wait, goes out as the pad has it
        if ((taps_.front().buttons & shown_) || ((shown_ & ~live) && (taps_.front().atMs != nowMs || releasedInWait_)))
            return static_cast<uint16_t>(btns | waiting());
        const Tap tap = taps_.front();
        taps_.pop_front();
        const uint16_t later = waiting();
        // a press whose button is still held, with no later press of it queued, goes on as the live hold
        release_ = static_cast<uint16_t>(tap.buttons & ~(live & ~later));
        if (tap.atMs != nowMs)   // it waited in the queue: timed from when it was seen, not as a live press
            pressAt_ = tap.atMs;
        else
            live_ = later == 0 && release_ == 0;   // seen and delivered by this sample with nothing behind it: the pad as it is
        return static_cast<uint16_t>((btns | later) & ~tap.buttons);
    }

    // records the buttons that went down since the last poll or sample, after dropping presses too old to deliver
    void note(uint16_t btns, double nowMs)
    {
        while (!taps_.empty() && nowMs - taps_.front().atMs > kMaxAgeMs)
            taps_.pop_front();
        const uint16_t live = static_cast<uint16_t>(~btns);
        const uint16_t down = static_cast<uint16_t>(live & ~held_);
        held_ = live;
        if (!down)
            return;
        if (taps_.size() < kMaxTaps)
            taps_.push_back({down, nowMs});
        else   // the queue is full: the press joins its last one, behind the others, instead of reaching a sample ahead of them
            taps_.back().buttons |= down;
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
    uint16_t shown_ = 0;     // active high: the buttons the last sample showed down
    uint16_t releasedInWait_ = 0;   // active high: of those, the ones a poll saw let go before this sample
    double pressAt_ = 0.0;   // pressAt()
    bool live_ = true;       // live()
};

// What the pad reads of a network wait (Taps::poll) see of the frame's state: the menu modes the wait began in (a menu screen and the
// game's mouse menus refresh them once per frame, and the wait holds the frames back, so they would lapse and change what a key
// means), and no wheel step (a notch stays for the frame's own reads, where the menus also read it). Set on the game thread.
struct WaitModes
{
    std::atomic<bool> polling{false}, menus{false}, gameMenu{false};   // atomic: the window thread asks inMenus too
    void begin(bool menusNow, bool gameMenuNow)
    {
        menus.store(menusNow, std::memory_order_relaxed);
        gameMenu.store(gameMenuNow, std::memory_order_relaxed);
        polling.store(true, std::memory_order_release);
    }
    // the modes a wait began in: when it ends they are stamped again (the frames that refresh them were held back, so the first sample
    // after a long wait would read them lapsed)
    struct Modes
    {
        bool menus = false, gameMenu = false;
    };
    Modes end()
    {
        polling.store(false, std::memory_order_release);
        return {menus.load(std::memory_order_relaxed), gameMenu.load(std::memory_order_relaxed)};
    }
    bool inMenus(bool now) const { return polling.load(std::memory_order_acquire) ? menus.load(std::memory_order_relaxed) : now; }
    bool inGameMenu(bool now) const { return polling.load(std::memory_order_acquire) ? gameMenu.load(std::memory_order_relaxed) : now; }
    bool stepsWheel() const { return !polling.load(std::memory_order_acquire); }
};
}
