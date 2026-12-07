// ABOUTME: The bytes of a recorded frame of drawing (thin spectators, docs/investigacoes/2026-12-06/thin-client): Out writes values,
// ABOUTME: arrays, vectors and structs through one field list per struct (io), In reads them back with bounds checks, Shape names a layout.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

namespace wotm::scenestream
{
    // A float as an IEEE 754 half (binary16), rounded to nearest even; a value that went through a half once comes back the same every
    // time after, so a frame recorded from one it played back records the same bytes
    inline uint16_t toHalf(float f)
    {
        uint32_t x = 0;
        std::memcpy(&x, &f, sizeof x);
        const uint32_t sign = (x >> 16) & 0x8000u, exp = (x >> 23) & 0xFFu;
        uint32_t mant = x & 0x7FFFFFu;
        if (exp == 0xFFu)   // infinity, or not a number
            return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x200u : 0u));
        const int e = static_cast<int>(exp) - 127 + 15;
        if (e >= 0x1F)
            return static_cast<uint16_t>(sign | 0x7C00u);
        if (e <= 0)   // a half too small for its exponent: a subnormal one, or zero
        {
            if (e < -10)
                return static_cast<uint16_t>(sign);
            mant |= 0x800000u;
            const int shift = 14 - e;
            uint32_t half = mant >> shift;
            const uint32_t rest = mant & ((1u << shift) - 1u), mid = 1u << (shift - 1);
            if (rest > mid || (rest == mid && (half & 1u)))
                ++half;
            return static_cast<uint16_t>(sign | half);
        }
        uint32_t half = (static_cast<uint32_t>(e) << 10) | (mant >> 13);
        const uint32_t rest = mant & 0x1FFFu;
        if (rest > 0x1000u || (rest == 0x1000u && (half & 1u)))
            ++half;   // a carry into the exponent is right, up to infinity
        return static_cast<uint16_t>(sign | half);
    }
    inline float fromHalf(uint16_t h)
    {
        const uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16, exp = (h >> 10) & 0x1Fu, mant = h & 0x3FFu;
        uint32_t x = sign;
        if (exp == 0x1Fu)
            x |= 0x7F800000u | (mant << 13);
        else if (exp != 0)
            x |= ((exp - 15u + 127u) << 23) | (mant << 13);
        else if (mant != 0)   // subnormal: made normal
        {
            int e = -1;
            uint32_t m = mant;
            do
            {
                ++e;
                m <<= 1;
            } while (!(m & 0x400u));
            x |= (static_cast<uint32_t>(127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
        }
        float f = 0.f;
        std::memcpy(&f, &x, sizeof f);
        return f;
    }

    // the largest finite half: a float past it would come back as infinity
    constexpr float kHalfMax = 65504.f;
    inline bool halfFit(float v) { return std::fabs(v) <= kHalfMax; }

    // A position in sixteenths of a unit (a stage is about 2,800 units across): exact back and forth within kSixteenthsReach; past it,
    // it is held at the edge. Infinity and not a number have codes of their own past the edge, so a position the drawing skips stays one
    constexpr float kSixteenthsReach = 1048576.f;
    constexpr int32_t kSixteenthsNaN = std::numeric_limits<int32_t>::min(), kSixteenthsInf = std::numeric_limits<int32_t>::max();
    inline bool sixteenthsFit(float v) { return std::fabs(v) < kSixteenthsReach; }
    inline int32_t toSixteenths(float v)
    {
        if (std::isnan(v))
            return kSixteenthsNaN;
        if (std::isinf(v))
            return v > 0.f ? kSixteenthsInf : -kSixteenthsInf;
        return static_cast<int32_t>(std::lround(std::clamp(v, -kSixteenthsReach, kSixteenthsReach) * 16.f));
    }
    inline float fromSixteenths(int32_t q)
    {
        if (q == kSixteenthsNaN)
            return std::numeric_limits<float>::quiet_NaN();
        if (q == kSixteenthsInf || q == -kSixteenthsInf)
            return q > 0 ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
        return static_cast<float>(q) / 16.f;
    }

    // A struct is recorded by one function that names its fields, `template <class A, class S> void io(A &a, S &s)` (S is the struct,
    // const when writing), so the writer and the reader can never disagree. Numbers go as they are in memory: little-endian on every
    // target the game builds for (x86-64, arm64, wasm32)
    class Out
    {
    public:
        template <class T> void operator()(const T &v)
        {
            if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
            {
                const auto *p = reinterpret_cast<const uint8_t *>(&v);
                b_.insert(b_.end(), p, p + sizeof v);
            }
            else if constexpr (std::is_array_v<T>)
            {
                for (size_t i = 0; i < std::extent_v<T>; ++i)
                    (*this)(v[i]);
            }
            else
                io(*this, v);
        }
        template <class T> void operator()(const std::vector<T> &v)
        {
            (*this)(static_cast<uint32_t>(v.size()));
            for (const T &e : v)
                (*this)(e);
        }
        // a value shared by several (a skinned item's palette): present or not, then the value
        template <class T> void operator()(const std::shared_ptr<T> &p)
        {
            (*this)(static_cast<uint8_t>(p ? 1 : 0));
            if (p)
                (*this)(*p);
        }
        // raw bytes as they are (a thin frame's particle RAM)
        void bytes(const uint8_t *p, size_t n) { b_.insert(b_.end(), p, p + n); }
        size_t size() const { return b_.size(); }
        std::vector<uint8_t> take() { return std::move(b_); }

    private:
        std::vector<uint8_t> b_;
    };

    // Reads what Out wrote; past the end, or a count longer than the bytes left could hold, makes it fail (ok() false) and every
    // value after that reads as zero
    class In
    {
    public:
        In(const uint8_t *p, size_t n) : p_(p), e_(p + n) {}
        explicit In(const std::vector<uint8_t> &b) : In(b.data(), b.size()) {}
        explicit In(std::vector<uint8_t> &&) = delete;   // it reads the bytes where they are: never a temporary's
        bool ok() const { return ok_; }
        bool done() const { return ok_ && p_ == e_; }
        size_t left() const { return static_cast<size_t>(e_ - p_); }
        void fail() { ok_ = false; }   // the caller found the bytes wrong (a count or an index out of bounds)
        // raw bytes into `p`; past the end it fails and leaves `p` as it was
        void bytes(uint8_t *p, size_t n)
        {
            if (!ok_ || left() < n)
            {
                ok_ = false;
                return;
            }
            std::memcpy(p, p_, n);
            p_ += n;
        }

        template <class T> void operator()(T &v)
        {
            if constexpr (std::is_same_v<T, bool>)   // 0 or 1 only: any other byte is no bool
            {
                uint8_t b = 0;
                (*this)(b);
                if (b > 1)
                    ok_ = false;
                v = ok_ && b == 1;
            }
            else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
            {
                if (!ok_ || left() < sizeof v)
                {
                    ok_ = false;
                    v = T{};
                    return;
                }
                std::memcpy(&v, p_, sizeof v);
                p_ += sizeof v;
            }
            else if constexpr (std::is_array_v<T>)
            {
                for (size_t i = 0; i < std::extent_v<T>; ++i)
                    (*this)(v[i]);
            }
            else
                io(*this, v);
        }
        // the elements one by one, so a count past the bytes there are fails before it makes room for itself (an element in memory can
        // be far bigger than in the bytes)
        template <class T> void operator()(std::vector<T> &v)
        {
            uint32_t n = 0;
            (*this)(n);
            v.clear();
            if (!ok_ || n > left())   // every element takes at least a byte
            {
                ok_ = false;
                return;
            }
            for (uint32_t i = 0; i < n && ok_; ++i)
            {
                T e{};
                (*this)(e);
                if (ok_)
                    v.push_back(std::move(e));
            }
            if (!ok_)
                v.clear();
        }
        template <class T> void operator()(std::shared_ptr<T> &p)
        {
            uint8_t has = 0;
            (*this)(has);
            if (has > 1)
                ok_ = false;
            if (!ok_ || has == 0)
            {
                p.reset();
                return;
            }
            auto v = std::make_shared<T>();
            (*this)(*v);
            p = std::move(v);
        }

    private:
        const uint8_t *p_, *e_;
        bool ok_ = true;
    };

    // The layout a set of field lists writes, as a number (FNV-1a over each field's kind, float or integer, and size in order, a vector's
    // and a shared value's element once): a record says it, and a reader with other lists (another build) refuses it instead of reading
    // shifted fields
    class Shape
    {
    public:
        template <class T> void operator()(const T &v)
        {
            if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
            {
                mix(std::is_floating_point_v<T> ? 'f' : 'i');
                mix(static_cast<uint8_t>(sizeof v));
            }
            else if constexpr (std::is_array_v<T>)
            {
                for (size_t i = 0; i < std::extent_v<T>; ++i)
                    (*this)(v[i]);
            }
            else
                io(*this, v);
        }
        template <class T> void operator()(const std::vector<T> &)
        {
            mix('v');
            (*this)(T{});
        }
        template <class T> void operator()(const std::shared_ptr<T> &)
        {
            mix('s');
            (*this)(T{});
        }
        uint64_t id() const { return h_; }

    private:
        void mix(uint8_t b) { h_ = (h_ ^ b) * 0x100000001B3ull; }
        uint64_t h_ = 0xCBF29CE484222325ull;
    };

    template <class A> constexpr bool kReading = std::is_same_v<A, In>;
    template <class A> constexpr bool kWriting = std::is_same_v<A, Out>;

    // Quantized fields (exact back and forth after the first time, so a frame recorded from one played back has the same bytes): a float
    // as a half, a position in sixteenths of a unit; arrays element by element
    template <class A, class F> void half(A &a, F &v)
    {
        if constexpr (std::is_array_v<std::remove_const_t<F>>)
            for (auto &e : v)
                half(a, e);
        else if constexpr (kReading<A>)
        {
            uint16_t h = 0;
            a(h);
            v = fromHalf(h);
        }
        else
            a(toHalf(v));
    }
    template <class A, class F> void sixteenths(A &a, F &v)
    {
        if constexpr (std::is_array_v<std::remove_const_t<F>>)
            for (auto &e : v)
                sixteenths(a, e);
        else if constexpr (kReading<A>)
        {
            int32_t q = 0;
            a(q);
            v = fromSixteenths(q);
        }
        else
            a(toSixteenths(v));
    }

    // Floats that all fit in halves go as halves after a flag byte 1; otherwise every one of them goes whole after a flag byte 0 (never as
    // an infinity: a point light's falloff or far position can pass a half's range). A layout (Shape) takes both ways
    template <class A, class F, size_t N> void halfOr(A &a, F (&v)[N])
    {
        uint8_t fits = 1;
        if constexpr (kWriting<A>)
            for (float e : v)
                fits = fits && halfFit(e);
        a(fits);
        if constexpr (kReading<A>)
            if (fits > 1)
                a.fail();
        if constexpr (!kReading<A> && !kWriting<A>)
            a(v);
        if (!fits)
            return a(v);
        half(a, v);
    }
    template <class A, class F> std::enable_if_t<std::is_floating_point_v<std::remove_const_t<F>>> halfOr(A &a, F &v)
    {
        std::remove_const_t<F> one[1] = {v};
        halfOr(a, one);
        if constexpr (!std::is_const_v<F>)
            v = one[0];
    }

    // A 4 x 4 matrix (translation in row 3): an affine one (last column 0, 0, 0, 1) whose 3 x 3 part fits in halves and whose translation
    // is within reach goes as 9 halves and 3 sixteenths after a flag byte 1, 31 bytes for 64; any other as its 16 floats after a flag byte 0.
    // A layout (Shape) takes both ways
    template <class A, class M> void matrix(A &a, M &m)
    {
        uint8_t affine = 1;
        if constexpr (kWriting<A>)
        {
            bool fits = m[0][3] == 0.f && m[1][3] == 0.f && m[2][3] == 0.f && m[3][3] == 1.f;
            for (int i = 0; i < 3; ++i)
                fits = fits && halfFit(m[i][0]) && halfFit(m[i][1]) && halfFit(m[i][2]) && sixteenthsFit(m[3][i]);
            affine = fits ? 1 : 0;
        }
        a(affine);
        if constexpr (kReading<A>)
            if (affine > 1)
                a.fail();
        if constexpr (!kReading<A> && !kWriting<A>)
            a(m);
        if (!affine)
            return a(m);
        for (int i = 0; i < 3; ++i)
            half(a, m[i][0]), half(a, m[i][1]), half(a, m[i][2]);
        sixteenths(a, m[3][0]), sixteenths(a, m[3][1]), sixteenths(a, m[3][2]);
        if constexpr (kReading<A>)
            m[0][3] = m[1][3] = m[2][3] = 0.f, m[3][3] = 1.f;
    }
}
