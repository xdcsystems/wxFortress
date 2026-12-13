// BioCore - BioSolvers.hpp: O(N) Hines (1984) tree solvers.
//   * Crank-Nicolson / Rannacher (2 x Backward-Euler half steps) cable voltage update with
//     the membrane linearised as I(V) ~ I0 + G (V - V_lin), G >= 0 (GHK tangent conductance).
//   * Implicit Backward-Euler Scharfetter-Gummel axial ion transport in molar form:
//       Vol_i (c_i^{n+1} - c_i^n) + dt * sum_j J_{i->j}(c^{n+1}) = 0
//     whose matrix is a column-diagonally-dominant M-matrix (positivity, exact conservation).
//   * commitIonFlux(): the single route by which transmembrane currents move ions.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "BioCore/BioMath.hpp"
#include "BioCore/BioTypes.hpp"

namespace BioCore {

// ---------------------------------------------------------------------------
// Transmembrane ion flux commit (fixes audited defects #8 and #9 structurally).
// I_pA is the outward-positive partial current carried by an ion of valence z over dt.
// The intracellular pool loses n = I * dt * 1e3 / (z F) [mM*um^3]; the extracellular
// shell (vol_extra = vol * kExtraVolumeRatio) gains exactly the same amount, so
// vol * c_in + vol_extra * c_out is conserved bit-for-bit up to rounding.
// The valence divisor is applied here once (z = +2 for Ca2+), never by callers.
// ---------------------------------------------------------------------------
inline double ionAmountFromCharge(double I_pA, int z, double dt_ms, double F) noexcept {
    return I_pA * dt_ms * kFcToAmountScale / (static_cast<double>(z) * F);
}

inline void commitIonFlux(double I_pA, int z, double dt_ms, double F,
                          double vol_in_inv, double vol_extra_inv,
                          double& c_in, double& c_out) noexcept {
    if (z == 0) return;
    const double n = ionAmountFromCharge(I_pA, z, dt_ms, F);
    c_in  -= n * vol_in_inv;
    c_out += n * vol_extra_inv;
}

inline void commitIonFlux(SegmentHotSoA& hot, std::size_t seg, int ion, double I_pA,
                          double dt_ms, double F) noexcept {
    commitIonFlux(I_pA, kIonValence[static_cast<std::size_t>(ion)], dt_ms, F, hot.vol_inv[seg],
                  hot.vol_extra_inv[seg], hot.intra(seg, ion), hot.extra(seg, ion));
}

// Hot-path form with the precomputed amount per charge kFcToAmountScale / (z F) (0 for z = 0).
inline void commitIonFluxScaled(SegmentHotSoA& hot, std::size_t seg, int ion, double I_pA,
                                double dt_ms, double amount_per_pA_ms) noexcept {
    const double n = I_pA * dt_ms * amount_per_pA_ms;
    hot.intra(seg, ion) -= n * hot.vol_inv[seg];
    hot.extra(seg, ion) += n * hot.vol_extra_inv[seg];
}

// B'(x) from a known B(x) without another exponential: B' = (B - B^2) / x - B.
// Well conditioned for x >= 0 only (B in (0, 1]); for x < 0, B ~ |x| and the formula cancels,
// so the derivative is taken from the reflection B'(x) = -B'(-x) - 1 with B(-x) evaluated
// directly (no subtraction of nearly equal numbers).
inline double bernoulliDerivFromValue(double x, double B) noexcept {
    if (std::abs(x) < 1e-3) {
        const double x2 = x * x;
        return -0.5 + x * (1.0 / 6.0 - x2 * (1.0 / 180.0));
    }
    if (x < 0.0) {
        const double Bs = bernoulli(-x);
        return -((Bs - Bs * Bs) / (-x) - Bs) - 1.0;
    }
    return (B - B * B) / x - B;
}

// B(u), B(-u), B'(u), B'(-u) from one exponential, evaluated at |u| so that no step subtracts
// nearly equal numbers: with a = |u|, B(-a) = B(a) + a and B'(-a) = -B'(a) - 1.
struct BernoulliPair {
    double Bp;   // B(u)
    double Bm;   // B(-u)
    double dBp;  // B'(u)
    double dBm;  // B'(-u)
};
// Same as bernoulliPair(u) from a known em1_abs = expm1(|u|) (ignored when |u| < 1e-4 or
// |u| > 700). For |z| = 2 the caller can pass expm1(2a) = em1 (em1 + 2) from the |z| = 1 value.
// B(a) for a = |u| >= 0 from em1_abs = expm1(a): series near 0, 0 beyond 700.
inline double bernoulliAbsFromExpm1(double a, double em1_abs) noexcept {
    if (a < 1e-4) {
        const double a2 = a * a;
        return 1.0 - 0.5 * a + a2 * (1.0 / 12.0 - a2 * (1.0 / 720.0));
    }
    if (a > 700.0) return 0.0;
    return a / em1_abs;
}
inline BernoulliPair bernoulliPairFromExpm1(double u, double em1_abs) noexcept {
    const double a = std::abs(u);
    const double s = bernoulliAbsFromExpm1(a, em1_abs);
    const double l = s + a;
    const double ds = bernoulliDerivFromValue(a, s);
    const double dl = -ds - 1.0;
    if (u >= 0.0) return BernoulliPair{s, l, ds, dl};
    return BernoulliPair{l, s, dl, ds};
}
inline BernoulliPair bernoulliPair(double u) noexcept {
    const double a = std::abs(u);
    return bernoulliPairFromExpm1(u, (a < 1e-4 || a > 700.0) ? 0.0 : bioExpm1(a));
}

// ---------------------------------------------------------------------------
// Geometry helpers
// ---------------------------------------------------------------------------
struct SegmentGeometry {
    double area_um2 = 0.0;
    double vol_um3 = 0.0;
    double half_length_um = 0.0;
    double cross_section_um2 = 0.0;
};

// length == 0 (or soma with length <= 2r) -> sphere of radius r; otherwise a cylinder.
SegmentGeometry computeGeometry(uint8_t segment_type, double length_um, double radius_um) noexcept;

// Axial conductance (nS) between two adjacent compartments: series of two half-cylinders.
double axialConductance_nS(const SegmentGeometry& a, const SegmentGeometry& b, double Ra_OhmCm) noexcept;

// Effective diffusion geometry A/L (um) between two adjacent compartments.
double diffusionGeometry_um(const SegmentGeometry& a, const SegmentGeometry& b) noexcept;

// ---------------------------------------------------------------------------
// Tree topology in Hines order: for every position i, parent[i] < i or parent[i] == -1.
// Several trees (neurons / components) may be concatenated.
// ---------------------------------------------------------------------------
struct IntraEdge {
    uint32_t a = 0;
    uint32_t b = 0;
    bool is_intracellular = true;
};

struct LoopEdge {
    uint32_t a = 0;        // segment index
    uint32_t b = 0;        // segment index
    double g_nS = 0.0;
    double geom_um = 0.0;
};

struct HinesTopology {
    std::size_t n = 0;
    std::vector<uint32_t> order;        // position -> segment
    std::vector<uint32_t> pos_of;       // segment -> position
    std::vector<int32_t>  parent;       // position -> parent position, -1 for a root
    std::vector<double>   g_parent;     // nS, axial conductance to parent
    std::vector<double>   geom_parent;  // um, diffusion geometry to parent
    std::vector<double>   g_sum;        // nS, sum of tree axial conductances per position
    std::vector<uint32_t> roots;        // root positions
    std::vector<LoopEdge> loop_edges;   // non-tree intracellular edges, integrated explicitly
};

// Build the Hines ordering. Components are rooted at their lowest-index soma (or lowest index).
// Returns false (and fills *error) on out-of-range or self-loop edges.
bool buildHinesTopology(const std::vector<SegmentGeometry>& geom,
                        const std::vector<uint8_t>& segment_type,
                        const std::vector<IntraEdge>& edges,
                        double Ra_OhmCm,
                        HinesTopology& out,
                        std::string* error);

struct HinesWorkspace {
    AlignedBuffer<double> diag;
    AlignedBuffer<double> rhs;
    AlignedBuffer<double> a_up;    // matrix entry (i, parent[i])
    AlignedBuffer<double> a_down;  // matrix entry (parent[i], i)
    AlignedBuffer<double> v_half;  // segment-indexed scratch
    AlignedBuffer<double> v_tmp;   // segment-indexed scratch

    void resize(std::size_t n) {
        diag.assign(n, 0.0);
        rhs.assign(n, 0.0);
        a_up.assign(n, 0.0);
        a_down.assign(n, 0.0);
        v_half.assign(n, 0.0);
        v_tmp.assign(n, 0.0);
    }
};

// Symmetric tree system with off-diagonals -g_par[i]. Solution overwrites rhs.
void hinesSolveSymmetric(std::size_t n, const int32_t* parent, const double* g_par,
                         double* diag, double* rhs) noexcept;

// General (non-symmetric) tree system: entry (i, p) = a_up[i], entry (p, i) = a_down[i].
// Solution overwrites rhs.
void hinesSolveGeneral(std::size_t n, const int32_t* parent, const double* a_up,
                       const double* a_down, double* diag, double* rhs) noexcept;

enum class VoltageScheme : uint8_t {
    CrankNicolson = 0,          // BE half step to t^{n+1/2}, then V^{n+1} = 2 V^{n+1/2} - V^n
    RannacherBackwardEuler = 1  // two BE half steps (L-stable smoothing at discontinuities)
};

struct VoltageStepInput {
    const double* C_m_pF = nullptr;  // segment-indexed
    const double* I0_pA = nullptr;   // outward membrane current at V_lin (includes explicit gap/loop terms)
    const double* G_nS = nullptr;    // tangent conductance, >= 0
    const double* I_ext_pA = nullptr;// injected current (inward positive)
    double dt_ms = 0.0;
    VoltageScheme scheme = VoltageScheme::CrankNicolson;
};

// Advance V (segment-indexed, in/out) by one step.
void hinesVoltageStep(const HinesTopology& topo, HinesWorkspace& ws,
                      const VoltageStepInput& in, double* V) noexcept;

// One Backward-Euler step of size h with linearisation point V_lin; V_start -> V_out.
void hinesVoltageBackwardEuler(const HinesTopology& topo, HinesWorkspace& ws,
                               const VoltageStepInput& in, double h_ms,
                               const double* V_start, const double* V_lin,
                               double* V_out) noexcept;

// Per-tree-edge Bernoulli terms for valence magnitude |z|: for position i with a parent,
// Bp[i] = B(u_i), Bm[i] = B(-u_i), u_i = |z| F (V_i - V_parent) / RT. Shared by every ion
// species with the same |z| (negative z swaps the two arrays).
void sgEdgeBernoulli(const HinesTopology& topo, int z_abs, const BioConstants& k,
                     const double* V_seg, double* Bp, double* Bm) noexcept;
// Both |z| = 1 and |z| = 2 edge terms from one expm1 per edge (expm1(2a) = em1 (em1 + 2)).
void sgEdgeBernoulli12(const HinesTopology& topo, const BioConstants& k, const double* V_seg,
                       double* B1p, double* B1m, double* B2p, double* B2m) noexcept;

// As sgMolarTransportBE, with precomputed edge Bernoulli terms for |z| (see sgEdgeBernoulli).
void sgMolarTransportBEPrecomputed(const HinesTopology& topo, HinesWorkspace& ws,
                                   int z, double D_um2_per_ms, const BioConstants& k,
                                   const double* Bp_abs, const double* Bm_abs,
                                   const double* V_seg, const double* vol_seg,
                                   double* conc, std::size_t stride, std::size_t offset,
                                   double dt_ms) noexcept;

// Implicit Backward-Euler Scharfetter-Gummel axial transport for one ion species.
// conc is segment-major with the given stride/offset (SegmentHotSoA::intra_ions layout).
void sgMolarTransportBE(const HinesTopology& topo, HinesWorkspace& ws,
                        int z, double D_um2_per_ms, const BioConstants& k,
                        const double* V_seg, const double* vol_seg,
                        double* conc, std::size_t stride, std::size_t offset,
                        double dt_ms) noexcept;

} // namespace BioCore
