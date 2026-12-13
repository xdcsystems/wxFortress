// BioCore - BioEngineDetail.hpp: private record types of BioEngine.cpp (little-endian snapshot
// writer / validating reader). Not part of the public include/BioCore interface.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "BioCore/BionCodec.hpp"
#include "BioCore/BioTypes.hpp"

namespace BioCore {
namespace detail {

// Appends little-endian scalars and arrays to a byte vector.
class SnapWriter {
public:
    explicit SnapWriter(std::vector<uint8_t>& out) : out_(out) {}

    void u8(uint8_t v) { out_.push_back(v); }
    void u32(uint32_t v) { Bion::writeU32LE(grow(4u), v); }
    void u64(uint64_t v) { Bion::writeU64LE(grow(8u), v); }
    void f64(double v) { Bion::writeF64LE(grow(8u), v); }
    void u8s(const uint8_t* p, std::size_t n) {
        uint8_t* d = grow(n);
        for (std::size_t i = 0; i < n; ++i) d[i] = p[i];
    }
    void u32s(const uint32_t* p, std::size_t n) {
        uint8_t* d = grow(4u * n);
        for (std::size_t i = 0; i < n; ++i) Bion::writeU32LE(d + 4u * i, p[i]);
    }
    void f64s(const double* p, std::size_t n) {
        uint8_t* d = grow(8u * n);
        for (std::size_t i = 0; i < n; ++i) Bion::writeF64LE(d + 8u * i, p[i]);
    }

private:
    uint8_t* grow(std::size_t n) {
        const std::size_t at = out_.size();
        out_.resize(at + n);
        return out_.data() + at;
    }
    std::vector<uint8_t>& out_;
};

// Bounds-checked reader. Every array read validates its values (finite doubles, indices below
// a bound); destinations are written only when `apply` is set, so a dry run validates a whole
// snapshot without touching the engine.
class SnapReader {
public:
    SnapReader(const uint8_t* p, std::size_t n, bool apply) noexcept : p_(p), n_(n), apply_(apply) {}

    bool ok() const noexcept { return ok_; }
    bool apply() const noexcept { return apply_; }
    bool atEnd() const noexcept { return ok_ && at_ == n_; }

    bool u8(uint8_t& v) noexcept {
        const uint8_t* q = take(1u);
        if (q == nullptr) return false;
        v = q[0];
        return true;
    }
    bool u32(uint32_t& v) noexcept {
        const uint8_t* q = take(4u);
        if (q == nullptr) return false;
        v = Bion::readU32LE(q);
        return true;
    }
    bool u64(uint64_t& v) noexcept {
        const uint8_t* q = take(8u);
        if (q == nullptr) return false;
        v = Bion::readU64LE(q);
        return true;
    }
    bool f64(double& v) noexcept {
        const uint8_t* q = take(8u);
        if (q == nullptr) return false;
        v = Bion::readF64LE(q);
        if (!std::isfinite(v)) return fail();
        return true;
    }
    // Reads n doubles (all finite) into dst when applying.
    bool f64s(double* dst, std::size_t n) noexcept {
        const uint8_t* q = take(8u * n);
        if (q == nullptr) return false;
        for (std::size_t i = 0; i < n; ++i) {
            const double v = Bion::readF64LE(q + 8u * i);
            if (!std::isfinite(v)) return fail();
            if (apply_) dst[i] = v;
        }
        return true;
    }
    // Reads n doubles, each inside [lo, hi], into dst when applying.
    bool f64sIn(double* dst, std::size_t n, double lo, double hi) noexcept {
        const uint8_t* q = take(8u * n);
        if (q == nullptr) return false;
        for (std::size_t i = 0; i < n; ++i) {
            const double v = Bion::readF64LE(q + 8u * i);
            if (!(v >= lo && v <= hi)) return fail();   // also rejects NaN
            if (apply_) dst[i] = v;
        }
        return true;
    }
    // Reads n bytes, each <= max_value, into dst when applying.
    bool u8s(uint8_t* dst, std::size_t n, uint8_t max_value) noexcept {
        const uint8_t* q = take(n);
        if (q == nullptr) return false;
        for (std::size_t i = 0; i < n; ++i) {
            if (q[i] > max_value) return fail();
            if (apply_) dst[i] = q[i];
        }
        return true;
    }
    // Reads n indices, each < bound (or kInvalidIndex when allowed), into dst when applying.
    bool u32s(uint32_t* dst, std::size_t n, uint32_t bound, bool allow_invalid) noexcept {
        const uint8_t* q = take(4u * n);
        if (q == nullptr) return false;
        for (std::size_t i = 0; i < n; ++i) {
            const uint32_t v = Bion::readU32LE(q + 4u * i);
            if (!(v < bound || (allow_invalid && v == kInvalidIndex))) return fail();
            if (apply_) dst[i] = v;
        }
        return true;
    }
    // The next n bytes must equal ref (structure check, never written).
    bool expectU8s(const uint8_t* ref, std::size_t n) noexcept {
        const uint8_t* q = take(n);
        if (q == nullptr) return false;
        for (std::size_t i = 0; i < n; ++i) {
            if (q[i] != ref[i]) return fail();
        }
        return true;
    }
    // The next n u32 values must equal ref (structure check, never written).
    bool expectU32s(const uint32_t* ref, std::size_t n) noexcept {
        const uint8_t* q = take(4u * n);
        if (q == nullptr) return false;
        for (std::size_t i = 0; i < n; ++i) {
            if (Bion::readU32LE(q + 4u * i) != ref[i]) return fail();
        }
        return true;
    }
    bool fail() noexcept {
        ok_ = false;
        return false;
    }

private:
    const uint8_t* take(std::size_t k) noexcept {
        if (!ok_ || k > n_ - at_) {
            ok_ = false;
            return nullptr;
        }
        const uint8_t* q = p_ + at_;
        at_ += k;
        return q;
    }

    const uint8_t* p_;
    std::size_t n_;
    std::size_t at_ = 0;
    bool apply_;
    bool ok_ = true;
};

} // namespace detail
} // namespace BioCore
