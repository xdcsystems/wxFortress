// BioCore - BioMath.hpp: exact double-precision numerical kernels.
// Smooth Bernoulli function, GHK current density and its tangent, exact HH vtrap,
// Rush-Larsen exponential integrator, Boltzmann helpers and a deterministic PRNG.
#pragma once

#include "BioCore/BioUnits.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace BioCore {

// Smooth Bernoulli function B(u) = u / (exp(u) - 1), <= 2 ULP across R.
inline double bernoulli(double u) noexcept {
    if (std::abs(u) < 1e-4) {
        const double u2 = u * u;
        return 1.0 - 0.5 * u + u2 * (1.0 / 12.0 - u2 * (1.0 / 720.0));
    }
    if (u > 700.0)  return 0.0;
    if (u < -700.0) return -u;
    return u / std::expm1(u);
}

// Derivative B'(u) < 0 everywhere (used for the exact positive GHK tangent conductance).
inline double bernoulliDeriv(double u) noexcept {
    if (std::abs(u) < 1e-3) {
        const double u2 = u * u;
        return -0.5 + u * (1.0 / 6.0 - u2 * (1.0 / 180.0));
    }
    if (u > 700.0)  return 0.0;
    if (u < -700.0) return -1.0;
    const double e = std::exp(u);
    const double em1 = std::expm1(u);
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

// Unconditionally L-stable Rush-Larsen exponential Euler in double.
inline double rushLarsen(double x, double x_inf, double dt_ms, double tau_ms) noexcept {
    if (tau_ms <= 1e-12 || dt_ms >= 37.0 * tau_ms) return x_inf;
    const double decay = -std::expm1(-dt_ms / tau_ms);
    return x + (x_inf - x) * decay;
}

// Exact exponential relaxation factor exp(-dt / tau) (dt-invariant decay).
inline double expDecay(double dt_ms, double tau_ms) noexcept {
    if (tau_ms <= 1e-12) return 0.0;
    return std::exp(-dt_ms / tau_ms);
}

// Boltzmann activation 1 / (1 + exp(-(V - Vh) / k)), k > 0.
inline double boltzmannAct(double V_mV, double vhalf_mV, double k_mV) noexcept {
    return 1.0 / (1.0 + std::exp(-(V_mV - vhalf_mV) / k_mV));
}

// Boltzmann inactivation 1 / (1 + exp((V - Vh) / k)), k > 0.
inline double boltzmannInact(double V_mV, double vhalf_mV, double k_mV) noexcept {
    return 1.0 / (1.0 + std::exp((V_mV - vhalf_mV) / k_mV));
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
