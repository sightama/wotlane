// ABOUTME: The bytes of a recorded frame of drawing (thin spectators, docs/investigacoes/2026-12-06/thin-client): Out writes values,
// ABOUTME: arrays, vectors and structs through one field list per struct (io), In reads them back with bounds checks.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

namespace wotm::scenestream
{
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
        bool ok() const { return ok_; }
        bool done() const { return ok_ && p_ == e_; }
        size_t left() const { return static_cast<size_t>(e_ - p_); }
        void fail() { ok_ = false; }   // the caller found the bytes wrong (a count or an index out of bounds)

        template <class T> void operator()(T &v)
        {
            if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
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
        template <class T> void operator()(std::vector<T> &v)
        {
            uint32_t n = 0;
            (*this)(n);
            if (!ok_ || n > left())   // every element takes at least a byte
            {
                ok_ = false;
                v.clear();
                return;
            }
            v.resize(n);
            for (T &e : v)
                (*this)(e);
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
}
