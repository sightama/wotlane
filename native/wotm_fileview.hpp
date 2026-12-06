// ABOUTME: The game's loaded files as the drawing reads them, from the retail fileStatus or a big fight's 32-file table. Read-only;
// ABOUTME: used by Scene (wotm_native.hpp) for textures and resources, tested in native/tests.
#pragma once

#include <cstdint>

#include "wotm_syms.h"
#include "wotm_bigfight.hpp"

namespace wotm {

// Retail fileStatus (14 slots), or in a fight of more than 8 monsters the 32-file table that replaces it (wotm_bigfight.hpp, marked
// at its base). Kinds: 0 TEX, 1 NGP, 2 RES; maxima: 0 maxTexId, 1 maxTexAddr, 2 maxResAddr. RamT reads guest RAM: u8/u16/u32(addr).
template <class RamT>
struct FileView {
    const RamT &ram;
    bool big;
    static constexpr uint32_t kRetail = wotm::sym::fileStatus;
    explicit FileView(const RamT &r) : ram(r), big(r.u32(bigfight::kBase) == bigfight::kMarker) {}
    int slots() const { return big ? int(bigfight::kSlots) - 1 : 14; }
    int count(int kind) const {
        if (big) return int(ram.u32(bigfight::FileTable::countAt(bigfight::Kind(kind))));
        static constexpr uint32_t kCount[3] = {0x38, 0x74, 0xB0};
        return ram.u8(kRetail + kCount[kind]);
    }
    // the kind's i-th address, and its end (the next one), for i up to the count
    uint32_t addr(int kind, int i) const {
        if (big) return ram.u32(bigfight::FileTable::arrayAt(bigfight::Kind(kind)) + 4 * uint32_t(i));
        static constexpr uint32_t kArray[3] = {0x00, 0x3C, 0x78};
        return ram.u32(kRetail + kArray[kind] + 4 * uint32_t(i));
    }
    uint8_t nameChar(int i, int c) const {
        return ram.u8((big ? bigfight::FileTable::nameAddr(uint32_t(i)) : kRetail + 0xB1 + 9 * uint32_t(i)) + uint32_t(c));
    }
    uint16_t max(int which, int i) const {
        if (big) return ram.u16(bigfight::FileTable::maxAt(bigfight::MaxKind(which), uint32_t(i)));
        static constexpr uint32_t kMax[3] = {0x130, 0x14C, 0x168};
        return ram.u16(kRetail + kMax[which] + 2 * uint32_t(i));
    }
};

} // namespace wotm
