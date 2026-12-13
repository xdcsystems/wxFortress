// BioCore - BioMath.hpp: exact double-precision numerical kernels.
// Smooth Bernoulli function, GHK current density and its tangent, exact HH vtrap,
// Rush-Larsen exponential integrator, Boltzmann helpers and a deterministic PRNG.
#pragma once

#include "BioCore/BioUnits.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace BioCore {

// ---------------------------------------------------------------------------
// Portable exp / expm1 built from IEEE-754 double operations only (SSE2, no x87, no FMA
// contraction required). Used on 32-bit x86, where the C library implements exp/expm1 on
// the x87 stack and is several times slower; 64-bit targets keep std::exp / std::expm1.
// Accuracy: < 2 ULP against a correctly rounded reference over the whole double range.
// Method: k = round(x / ln2), Cody-Waite reduction r = (x - k LN2_HI) - k LN2_LO with the
// rounding error of r carried as a correction term, a degree-13 Taylor polynomial for
// expm1(r) on |r| <= ln2 / 2, and a two-step 2^k scaling near overflow and in the
// subnormal range.
// ---------------------------------------------------------------------------
namespace detail {

inline constexpr double kExpLn2Hi  = 6.93147180369123816490e-01;  // 0x3FE62E42FEE00000
inline constexpr double kExpLn2Lo  = 1.90821492927058770002e-10;  // ln2 - LN2_HI
inline constexpr double kExpInvLn2 = 1.44269504088896338700e+00;
inline constexpr double kExpOverflow  = 709.782712893384;          // largest x with finite exp(x)
inline constexpr double kExpUnderflow = -745.1332191019412;        // exp(x) = +0 below
inline constexpr double kExpm1Small   = 0.34657359027997264;       // ln2 / 2

// 2^k for k in [-1022, 1023] (exact, built from the exponent bits).
inline double pow2i(int k) noexcept {
    const uint64_t bits = static_cast<uint64_t>(static_cast<int64_t>(k) + 1023) << 52;
    double s;
    std::memcpy(&s, &bits, sizeof s);
    return s;
}

// expm1(r) - r - r^2 / 2 is r^3 * q(r): Taylor coefficients 1/3! ... 1/13!.
inline double expm1Tail(double r) noexcept {
    double q = 1.0 / 6227020800.0;
    q = q * r + 1.0 / 479001600.0;
    q = q * r + 1.0 / 39916800.0;
    q = q * r + 1.0 / 3628800.0;
    q = q * r + 1.0 / 362880.0;
    q = q * r + 1.0 / 40320.0;
    q = q * r + 1.0 / 5040.0;
    q = q * r + 1.0 / 720.0;
    q = q * r + 1.0 / 120.0;
    q = q * r + 1.0 / 24.0;
    q = q * r + 1.0 / 6.0;
    return q;
}

// expm1(r) for |r| <= ln2/2 + tiny, without cancellation (r is the leading term).
inline double expm1Small(double r) noexcept {
    const double r2 = r * r;
    return r + (0.5 * r2 + r2 * r * expm1Tail(r));
}

// Reduction x = k ln2 + r + c (|r| <= ln2/2, c = rounding error of r). Returns expm1(r + c)
// as the unevaluated sum r + lo, so callers can add the leading term last.
inline double expm1Reduced(double x, int& k, double& lo_out) noexcept {
    const double t = x * kExpInvLn2;
    k = static_cast<int>(t < 0.0 ? t - 0.5 : t + 0.5);
    const double kd = static_cast<double>(k);
    const double hi = x - kd * kExpLn2Hi;   // exact (LN2_HI has 11 trailing zero bits)
    const double lo = kd * kExpLn2Lo;
    const double r = hi - lo;
    const double c = (hi - r) - lo;
    const double r2 = r * r;
    const double tail = 0.5 * r2 + r2 * r * expm1Tail(r);
    lo_out = tail + (c + c * (r + tail));   // expm1(r + c) ~ expm1(r) + c e^r
    return r;
}

inline double portableExp(double x) noexcept {
    if (!(x == x)) return x + x;                  // NaN in, (quiet) NaN out
    if (x > kExpOverflow) return HUGE_VAL;        // also +Inf
    if (x < kExpUnderflow) return 0.0;            // also -Inf
    if (x > -kExpm1Small && x < kExpm1Small) return 1.0 + expm1Small(x);
    int k = 0;
    double lo = 0.0;
    const double r = expm1Reduced(x, k, lo);
    const double y = 1.0 + (r + lo);
    if (k > 1023) return y * pow2i(k - 1) * 2.0;                     // near overflow
    if (k < -1021) return (y * pow2i(k + 1000)) * pow2i(-1000);      // subnormal result
    return y * pow2i(k);
}

inline double portableExpm1(double x) noexcept {
    if (!(x == x)) return x + x;                  // NaN in, (quiet) NaN out
    if (x == 0.0) return x;                       // keeps the sign of -0.0
    if (x > -kExpm1Small && x < kExpm1Small) return expm1Small(x);
    if (x < -37.0) return -1.0;                   // e^x below half an ULP of 1 (also -Inf)
    if (x > kExpOverflow) return HUGE_VAL;        // also +Inf
    int k = 0;
    double lo = 0.0;
    const double r = expm1Reduced(x, k, lo);
    if (k > 56) return portableExp(x) - 1.0;      // the -1 is below half an ULP
    const double s = pow2i(k);
    // k <= -1: |s (r + lo)| <= 0.21, one final rounding (the same form on both sides of every
    // k <= -1 boundary keeps expm1 monotone). k >= 1: s - 1 and s * r are exact.
    if (k < 0) return (s - 1.0) + s * (r + lo);
    return ((s - 1.0) + s * r) + s * lo;
}

} // namespace detail

#if defined(__i386__) || defined(_M_IX86)
#define BIOCORE_PORTABLE_EXP 1
inline double bioExp(double x) noexcept { return detail::portableExp(x); }
inline double bioExpm1(double x) noexcept { return detail::portableExpm1(x); }
#else
#define BIOCORE_PORTABLE_EXP 0
inline double bioExp(double x) noexcept { return std::exp(x); }
inline double bioExpm1(double x) noexcept { return std::expm1(x); }
#endif

// Smooth Bernoulli function B(u) = u / (exp(u) - 1), <= 2 ULP across R.
inline double bernoulli(double u) noexcept {
    if (std::abs(u) < 1e-4) {
        const double u2 = u * u;
        return 1.0 - 0.5 * u + u2 * (1.0 / 12.0 - u2 * (1.0 / 720.0));
    }
    if (u > 700.0)  return 0.0;
    if (u < -700.0) return -u;
    return u / bioExpm1(u);
}

// Derivative B'(u) < 0 everywhere (used for the exact positive GHK tangent conductance).
inline double bernoulliDeriv(double u) noexcept {
    if (std::abs(u) < 1e-3) {
        const double u2 = u * u;
        return -0.5 + u * (1.0 / 6.0 - u2 * (1.0 / 180.0));
    }
    if (u > 700.0)  return 0.0;
    if (u < -700.0) return -1.0;
    const double e = bioExp(u);
    const double em1 = bioExpm1(u);
    return (e * (1.0 - u) - 1.0) / (em1 * em1);
}

// Electric current density per permeability (I / P, C/m^3 for mM inputs), outward positive.
// NOTE: Already includes z * F -- callers MUST NOT multiply by z * F again.
inline double ghkCurrentFactor(double V_mV, int z, double c_in, double c_out,
                               double F = kFaraday, double R = kGasConst,
                               double T = kTemp37K) noexcept {
    const double zf = static_cast<double>(z) * F;
    const double u = zf * (V_mV * 1e-3) / (R * T);
    return zf * (c_in * bernoulli(-u) - c_out * bernoulli(u));
}

// Fixed-gate positive GHK tangent conductance d(I/P)/dV_mV > 0 for Hines diagonal stability.
inline double ghkTangentFactorPerMV(double V_mV, int z, double c_in, double c_out,
                                    double F = kFaraday, double R = kGasConst,
                                    double T = kTemp37K) noexcept {
    const double zf = static_cast<double>(z) * F;
    const double u = zf * (V_mV * 1e-3) / (R * T);
    const double du_dVmV = (zf * 1e-3) / (R * T);
    return zf * du_dVmV * (-c_in * bernoulliDeriv(-u) - c_out * bernoulliDeriv(u));
}

// GHK membrane current in pA for permeability P (um/ms), area (um^2) and open fraction.
// (um/ms) * (C/m^3) * um^2 = 1e-6 m/1e-3 s * C/m^3 * 1e-12 m^2 = 1e-15 A = 1e-3 pA.
inline constexpr double kGhkToPa = 1e-3;

inline double ghkCurrent_pA(double P_um_per_ms, int z, double V_mV, double c_in, double c_out,
                            double area_um2, double open, const BioConstants& k) noexcept {
    return P_um_per_ms * area_um2 * open * kGhkToPa *
           ghkCurrentFactor(V_mV, z, c_in, c_out, k.F, k.R, k.T);
}

// Matching tangent conductance in nS (pA / mV).
inline double ghkTangent_nS(double P_um_per_ms, int z, double V_mV, double c_in, double c_out,
                            double area_um2, double open, const BioConstants& k) noexcept {
    return P_um_per_ms * area_um2 * open * kGhkToPa *
           ghkTangentFactorPerMV(V_mV, z, c_in, c_out, k.F, k.R, k.T);
}

// Exact hhVtrapExact(x, y) = x / (1 - exp(-x/y)) = y * B(-x/y)
// (Note: opposite argument sign vs NEURON's x / (exp(x/y) - 1) = y * B(x/y))
inline double hhVtrapExact(double x, double y) noexcept {
    if (std::abs(y) < 1e-15) return 0.0;
    return y * bernoulli(-x / y);
}

// Rush-Larsen relaxation factor 1 - exp(-dt / tau); exactly 1.0 when tau is negligible
// against dt (the update then snaps to x_inf). Hoist it out of loops for a constant tau.
inline double rushLarsenFactor(double dt_ms, double tau_ms) noexcept {
    if (tau_ms <= 1e-12 || dt_ms >= 37.0 * tau_ms) return 1.0;
    return -bioExpm1(-dt_ms / tau_ms);
}

// Rush-Larsen update with a precomputed factor: bit-identical to rushLarsen().
inline double rushLarsenApply(double x, double x_inf, double factor) noexcept {
    if (factor == 1.0) return x_inf;
    return x + (x_inf - x) * factor;
}

// Unconditionally L-stable Rush-Larsen exponential Euler in double.
inline double rushLarsen(double x, double x_inf, double dt_ms, double tau_ms) noexcept {
    return rushLarsenApply(x, x_inf, rushLarsenFactor(dt_ms, tau_ms));
}

// Exact exponential relaxation factor exp(-dt / tau) (dt-invariant decay).
inline double expDecay(double dt_ms, double tau_ms) noexcept {
    if (tau_ms <= 1e-12) return 0.0;
    return bioExp(-dt_ms / tau_ms);
}

// Boltzmann activation 1 / (1 + exp(-(V - Vh) / k)), k > 0.
inline double boltzmannAct(double V_mV, double vhalf_mV, double k_mV) noexcept {
    return 1.0 / (1.0 + bioExp(-(V_mV - vhalf_mV) / k_mV));
}

// Boltzmann inactivation 1 / (1 + exp((V - Vh) / k)), k > 0.
inline double boltzmannInact(double V_mV, double vhalf_mV, double k_mV) noexcept {
    return 1.0 / (1.0 + bioExp((V_mV - vhalf_mV) / k_mV));
}

// Hill function x^n / (x^n + K^n), defined as 0 for x <= 0.
inline double hill(double x, double K, double n) noexcept {
    if (!(x > 0.0)) return 0.0;
    if (n == 4.0) {   // synaptotagmin release (n = 4): exact products instead of pow()
        const double x2 = x * x, k2 = K * K;
        const double xn = x2 * x2;
        return xn / (xn + k2 * k2);
    }
    const double xn = std::pow(x, n);
    return xn / (xn + std::pow(K, n));
}

// Nernst potential (mV) for valence z.
inline double nernst_mV(int z, double c_in, double c_out, const BioConstants& k) noexcept {
    if (z == 0 || !(c_in > 0.0) || !(c_out > 0.0)) return 0.0;
    return k.rtOverF_mV() / static_cast<double>(z) * std::log(c_out / c_in);
}

inline double clampValue(double x, double lo, double hi) noexcept {
    return (std::min)((std::max)(x, lo), hi);
}

// Deterministic xoshiro256** PRNG seeded by splitmix64 (no C library PRNG).
struct BioRng {
    uint64_t s[4]{};
    explicit BioRng(uint64_t seed) noexcept {
        auto splitmix = [](uint64_t& x) noexcept {
            uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
            return z ^ (z >> 31);
        };
        for (int i = 0; i < 4; ++i) s[i] = splitmix(seed);
    }
    uint64_t nextU64() noexcept {
        const uint64_t t1 = s[1] * 5ULL;
        const uint64_t result = ((t1 << 7) | (t1 >> 57)) * 9ULL;
        const uint64_t t = s[1] << 17;
        s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3];
        s[2] ^= t;
        s[3] = (s[3] << 45) | (s[3] >> 19);
        return result;
    }
    double nextUniform01() noexcept {
        return static_cast<double>(nextU64() >> 11) * (1.0 / 9007199254740992.0);
    }
};

} // namespace BioCore
