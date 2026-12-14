// ABOUTME: The shadow silhouette's cache key (Scene::shadowKey): a 64-bit hash of quantized values, positions in 1/4 unit and
// ABOUTME: rotations in 1/1024, so the last bits a view's walk changes leave it alone. Pure, unit-tested; no raylib.
#pragma once
#include <cmath>
#include <cstdint>

namespace wotm::shadowkey {

// f * scale to the nearest integer, halves up, in any floating-point rounding mode: floor and the conversion don't follow the mode, the
// addition only for a value within an ulp of a half (f32.floor in wasm, where llround is a library call); every NaN and infinity to
// one value apart from numbers
inline int64_t quant(float f, float scale) {
    const float x = f * scale;
    return std::isfinite(x) && std::fabs(x) < 9.0e18f ? int64_t(std::floor(x + 0.5f)) : INT64_MIN;
}

class Hash {
public:
    void mix(int64_t v) {   // one multiply and shift a value (a word at a time, not a byte)
        h_ = (h_ ^ uint64_t(v)) * 0x100000001B3ull;
        h_ ^= h_ >> 29;
    }
    void q(float f, float scale) { mix(quant(f, scale)); }
    // An affine matrix, row-major as wotm::M4 keeps it: rows 0 to 2 (the rotation and scale) in 1/1024, row 3 (the translation) in 1/4
    void matrix(const float (&m)[4][4]) {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) q(m[r][c], r == 3 ? 4.f : 1024.f);
    }
    uint64_t value() const { return h_; }

private:
    uint64_t h_ = 1469598103934665603ull;
};

}  // namespace wotm::shadowkey
