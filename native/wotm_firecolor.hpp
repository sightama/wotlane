// ABOUTME: A custom monster's or skin's "fireColor"/"shotColor" (MODS.md): which particle presets take it, the tag a created system
// ABOUTME: carries (preset + color, read by the drawing in wotm_fx.hpp) and the recolor that keeps brightness, alpha and the white core.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace wotm::firecolor
{
// Togera's fire particle presets: breath core and breath, flash, hit and sparks, special hit, crowd control, breath sparks. Dust, smoke
// and the white flash are left alone.
inline bool togeraFire(uint32_t preset)
{
    switch (preset)
    {
    case 8: case 36: case 51: case 80: case 81: case 95: case 132: case 148: return true;
    default: return false;
    }
}

// The tag of fx[i] when it is created: preset + 1 in the high byte, 0xRRGGBB below; 0 = the game's colors
inline uint32_t tag(uint32_t preset, uint32_t rgb)
{
    return (rgb & 0xFFFFFFu) ? ((preset + 1u) << 24 | (rgb & 0xFFFFFFu)) : 0u;
}
// The tint (0x01RRGGBB) for a system that still holds `preset`; 0 when the tag is another preset's (the slot was reused) or none
inline uint32_t tintOf(uint32_t t, uint32_t preset)
{
    return t && (t >> 24) == preset + 1u ? 0x01000000u | (t & 0xFFFFFFu) : 0u;
}

// A drawing color (0xAABBGGRR) in tint `t` (0x01RRGGBB) with the same brightness: v = the largest channel, s = the saturation; the
// saturated part takes the tint (normalized to a largest channel of 1) and the white part stays white. Alpha untouched.
inline uint32_t recolor(uint32_t c, uint32_t t)
{
    if (!t)
        return c;
    const float ch[3] = {float(c & 255), float((c >> 8) & 255), float((c >> 16) & 255)};
    const float v = std::max({ch[0], ch[1], ch[2]}), mn = std::min({ch[0], ch[1], ch[2]});
    if (!(v > 0.f))
        return c;
    const float s = (v - mn) / v;
    const float T[3] = {float((t >> 16) & 255), float((t >> 8) & 255), float(t & 255)};
    const float tm = std::max({T[0], T[1], T[2], 1.f});
    uint32_t out = c & 0xFF000000u;
    for (int k = 0; k < 3; ++k)
        out |= uint32_t(std::clamp(v * (1.f - s + s * T[k] / tm) + 0.5f, 0.f, 255.f)) << (8 * k);
    return out;
}

// "#RRGGBB" (or "RRGGBB") -> 0x01RRGGBB; 0 when it is not 6 hex digits
inline uint32_t parse(std::string s)
{
    if (!s.empty() && s[0] == '#')
        s.erase(0, 1);
    if (s.size() != 6 || s.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
        return 0u;
    return 0x01000000u | (uint32_t(std::stoul(s, nullptr, 16)) & 0xFFFFFFu);
}
} // namespace wotm::firecolor
