// ABOUTME: Gameplay modifiers (Super Jump, Fast Monsters, Turbo, Glass, Grow, Kills): names, bits, the list text the lobby, launcher and WOTM_MODIFIERS
// ABOUTME: use, their fixed strengths, and turbo's frame and clock math. Shared by the runtime, the settings and wotm_server.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>

#include "../wotm_guestmem.hpp"

namespace wotm::modifiers
{
enum Bit
{
    Jump = 1,    // Super Jump: moon gravity (TheGame::m_gravity x kJumpGravity)
    Fast = 2,    // Fast Monsters: walk, run, dash and ram x kFastSpeed, foot acceleration x kFastAccel, animations x kFastAnim
    Turbo = 4,   // the whole fight at 2x: 2 fields per frame, each frame paced at 1 vsync
    Glass = 8,   // the global world: a monster takes kGlassTakenMilli/1000 times the damage
    Grow = 16,   // the global world: a monster's damage dealt and drawn size grow with its kill streak (growPowerMilli, growSizeMilli)
    Kills = 32,  // the fight counts kills and deaths per monster (wotm_lms::g_book) and publishes them to the page
};
inline constexpr int kCount = 6;
inline constexpr const char *kNames[kCount] = {"jump", "fast", "turbo", "glass", "grow", "kills"};   // canonical order: bit i = 1 << i
inline constexpr float kJumpGravity = 0.45f;
inline constexpr float kFastSpeed = 1.5f;
inline constexpr float kFastAccel = 4.f;   // well above kFastSpeed: walk and run reach their faster speed almost at once
inline constexpr float kFastAnim = 1.5f;   // every animation of a monster (attacks and their hit windows follow)

// Glass and Grow (the global world), in integer thousandths so every PC computes the same numbers. Glass: a monster takes
// kGlassTakenMilli/1000 times the damage. Grow: with k kills a monster deals (1000 + kGrowPowerMilli k)/1000 times the damage and is
// drawn at (1000 + kGrowSizeMilli k)/1000 of its size, up to kGrowMaxSizeMilli; the camera distance follows the size so the camera
// stays outside the monster. The hit volumes follow the drawn size (BodyScope, below: the body dimensions the game reads while a monster
// updates, moves, fights and collides); the world collision radii against buildings keep the normal size.
inline constexpr int kGlassTakenMilli = 3000;
inline constexpr int kGrowPowerMilli = 80, kGrowSizeMilli = 50, kGrowMaxSizeMilli = 1500;
inline constexpr int kGrowMaxKills = 1000;   // the count is capped here so the arithmetic never overflows

inline int glassTakenMilli() { return kGlassTakenMilli; }
inline int growKills(int kills) { return kills < 0 ? 0 : kills > kGrowMaxKills ? kGrowMaxKills : kills; }
inline int growPowerMilli(int kills) { return 1000 + kGrowPowerMilli * growKills(kills); }
inline int growSizeMilli(int kills)
{
    const int size = 1000 + kGrowSizeMilli * growKills(kills);
    return size > kGrowMaxSizeMilli ? kGrowMaxSizeMilli : size;
}
inline int growCameraMilli(int kills) { return growSizeMilli(kills); }

// A monster's drawn size is its _cs (include/hieri_types.h): scaleMe at +0xF, scale (x, y, z) at +0x80. Writes `size` there when the whole
// structure lies inside the `ramSize` bytes of guest RAM at `ram` (a stale or null pointer writes nothing); false when it did not.
inline constexpr uint32_t kCsScaleMe = 0xFu, kCsScale = 0x80u;
inline bool writeCsScale(uint8_t *ram, uint32_t ramSize, uint32_t cs, float size)
{
    if (cs < 0x1000u || cs > ramSize || ramSize - cs < kCsScale + 12u)
        return false;
    wotm::guestmem::put<uint8_t>(ram, cs + kCsScaleMe, 1);   // marks the pages: the rollback snapshot copies only written pages
    for (uint32_t i = 0; i < 3; ++i)
        wotm::guestmem::put<float>(ram, cs + kCsScale + 4u * i, size);
    return true;
}

// A monster's hit volumes follow its size: the body dimensions (Monster::m_bodyHeight, m_heightAboveCOG, m_rearOffset, m_width) and the reach the
// climb's body probe uses (Monster +0x2BC) are scaled by the same factor as the drawn model, but only for one stretch of game code (a BodyScope).
// Nothing in the translated game writes these fields while a fight runs (only Monster::initDynamics and collisInitPoints do, both reached only from
// Monster::initAfterDbLoad at the level's load), so the saved base goes back by the address it came from, whatever happened in between, and
// restore() counts a field that no longer held what the scope wrote (never expected: the scope's user logs it). The rollback snapshot is only
// taken from rtMain's fight loop, never inside a stretch, so no snapshot or joiner's state holds a scaled value.
inline constexpr uint32_t kBodyDims = 5;
inline constexpr uint32_t kBodyDimOffsets[kBodyDims] = {0xB4u, 0xB8u, 0xC0u, 0xC4u, 0x2BCu};
inline bool bodyInRam(uint32_t ramSize, uint32_t m) { return m >= 0x1000u && m <= ramSize && ramSize - m >= 0x2BCu + 4u; }

class BodyScope
{
public:
    static constexpr int kMaxMonsters = 24;
    // Scales the monsters at addrs[0..n) (guest addresses) by milli[i]/1000 unless `depth` says a scope is open already (then this one does nothing).
    // A factor of 1000 and an address that is no monster are left alone. The addresses are copied: the caller's table may change meanwhile.
    BodyScope(uint8_t *ram, uint32_t ramSize, int &depth, const uint32_t *addrs, const int *milli, int n) : ram_(ram), depth_(depth)
    {
        if (depth_ != 0)
            return;
        owner_ = true;
        ++depth_;
        for (int i = 0; i < n && count_ < kMaxMonsters; ++i)
        {
            if (milli[i] == 1000 || !bodyInRam(ramSize, addrs[i]))
                continue;
            Entry &e = entries_[count_++];
            e.m = addrs[i];
            const float factor = static_cast<float>(milli[i]) / 1000.f;
            for (uint32_t d = 0; d < kBodyDims; ++d)
            {
                std::memcpy(&e.base[d], ram_ + e.m + kBodyDimOffsets[d], 4);
                e.scaled[d] = e.base[d] * factor;
                wotm::guestmem::put<float>(ram_, e.m + kBodyDimOffsets[d], e.scaled[d]);
            }
        }
    }
    BodyScope(const BodyScope &) = delete;
    BodyScope &operator=(const BodyScope &) = delete;
    ~BodyScope() { restore(); }

    bool active() const { return owner_ && !restored_; }

    // Puts every saved base back (the exact bits) and opens the way for the next scope; the number of fields that did not hold what was written
    int restore()
    {
        if (!owner_ || restored_)
            return 0;
        restored_ = true;
        int changed = 0;
        for (int i = 0; i < count_; ++i)
            for (uint32_t d = 0; d < kBodyDims; ++d)
            {
                float now;
                std::memcpy(&now, ram_ + entries_[i].m + kBodyDimOffsets[d], 4);
                changed += std::memcmp(&now, &entries_[i].scaled[d], 4) != 0 ? 1 : 0;
                wotm::guestmem::put<float>(ram_, entries_[i].m + kBodyDimOffsets[d], entries_[i].base[d]);
            }
        --depth_;
        return changed;
    }

private:
    struct Entry
    {
        uint32_t m = 0;
        float base[kBodyDims] = {};
        float scaled[kBodyDims] = {};
    };
    uint8_t *ram_;
    int &depth_;
    Entry entries_[kMaxMonsters];
    int count_ = 0;
    bool owner_ = false, restored_ = false;
};

// An animation clip's clock (_animControlNode +0x14..+0x1C): its time is startTime + fields * deltaTime, where fields is
// now - startField while it runs and startField itself while paused. deltaTime is the signed playback speed.
struct ClipClock
{
    uint32_t startField;
    float startTime;
    float deltaTime;
};

inline float clipTime(const ClipClock &c, bool running, uint32_t now)
{
    const int fields = static_cast<int>(running ? now - c.startField : c.startField);
    return static_cast<float>(fields) * c.deltaTime + c.startTime;
}

// Multiply the clip's speed by `factor` from field `now` on, with no jump in its time
inline void rescaleClip(ClipClock &c, bool running, uint32_t now, float factor)
{
    c.startTime = clipTime(c, running, now);
    c.startField = running ? now : 0u;
    c.deltaTime *= factor;
}

// "turbo,jump" -> Jump | Turbo: comma list in any order, spaces around names ignored, repeats allowed, "" = none. An unknown or
// empty name returns false and leaves `bits` alone.
inline bool parse(const std::string &list, int &bits)
{
    int out = 0;
    if (list.find_first_not_of(' ') == std::string::npos)
    {
        bits = 0;
        return true;
    }
    size_t at = 0;
    while (true)
    {
        const size_t comma = list.find(',', at);
        std::string name = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        name.erase(0, name.find_first_not_of(' '));
        name.erase(name.find_last_not_of(' ') + 1);
        int bit = 0;
        for (int i = 0; i < kCount; ++i)
            if (name == kNames[i])
                bit = 1 << i;
        if (!bit)
            return false;
        out |= bit;
        if (comma == std::string::npos)
            break;
        at = comma + 1;
    }
    bits = out;
    return true;
}

// Bits -> list in canonical order ("jump,turbo"); 0 = ""
inline std::string format(int bits)
{
    std::string s;
    for (int i = 0; i < kCount; ++i)
        if (bits & (1 << i))
            s += (s.empty() ? "" : ",") + std::string(kNames[i]);
    return s;
}

// Fixed-step frame shape: game fields each frame advances, and host vsyncs it lasts (`step` = WOTM_FIXEDSTEP)
inline int fieldsPerFrame(int step, int bits) { return bits & Turbo ? 2 : step; }
inline int vsyncsPerFrame(int step, int bits) { return bits & Turbo ? 1 : step; }

// Offline turbo clock: the host clock seen by the game runs `scale` times faster from the switch (host0 -> game0), so the game's
// time stays continuous across the switch. Unsigned arithmetic: the 32-bit tick counter wraps the same way the game's does.
inline uint32_t scaledClock(uint32_t host, uint32_t host0, uint32_t game0, uint32_t scale) { return game0 + (host - host0) * scale; }
} // namespace wotm::modifiers
