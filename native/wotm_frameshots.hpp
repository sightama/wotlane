// ABOUTME: WOTM_FRAMESHOTS: which presented frames to capture, by fight frame (g_frame), so two builds capture the same frames of a
// ABOUTME: deterministic fight. Pure, unit-tested; the present (wotm_present.inc) reads the frame back.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace wotm {

class FrameShots {
public:
    static constexpr uint32_t kNone = UINT32_MAX;

    // "300,600,..." (fight frames, ascending); whatever doesn't parse ends the list
    explicit FrameShots(const char *list) {
        for (const char *p = list; p && *p;) {
            char *e = nullptr;
            const unsigned long v = std::strtoul(p, &e, 10);
            if (e == p) break;
            frames_.push_back(uint32_t(v));
            if (*e != ',') break;
            p = e + 1;
        }
    }
    bool any() const { return !frames_.empty(); }
    // The fight frame a picture shows: the drawn scene's (its snapshot's g_frame, which can lag the game's live counter `live`), or the
    // live counter while no scene is drawn
    static uint32_t shownFrame(bool drawn, uint32_t drawnFrame, uint32_t live) { return drawn ? drawnFrame : live; }
    // The listed frame to capture now that the presented frame is `frame`: the next one not taken yet, once `frame` has reached it
    // (a frame the presentation skipped is taken at the next one it presents); kNone otherwise
    uint32_t take(uint32_t frame) {
        if (next_ >= frames_.size() || frame < frames_[next_]) return kNone;
        return frames_[next_++];
    }

private:
    std::vector<uint32_t> frames_;
    size_t next_ = 0;
};

}  // namespace wotm
