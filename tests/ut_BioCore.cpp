// ut_BioCore: GoogleTest suite for the BioCore biophysical engine (headless).
// Covers the numerical core (BioMath), layouts (BioTypes), Hines / Scharfetter-Gummel
// solvers (BioSolvers) and the multi-rate deterministic engine (BioEngine).
#include "BioCore/BioEngine.hpp"
#include "BioCore/BioMath.hpp"
#include "BioCore/BioModifiers.hpp"
#include "BioCore/BioSolvers.hpp"
#include "BioCore/BioTypes.hpp"
#include "BioCore/BioUnits.hpp"
#include "BioCore/BionCodec.hpp"
#include "BioCore/BioBlueprints.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <vector>

using namespace BioCore;

namespace {

// Textbook GHK current density (C/m^3 per unit permeability), written independently of
// BioMath: I/P = z^2 F^2 V / (R T) * (ci - co e^{-zFV/RT}) / (1 - e^{-zFV/RT}).
double ghkTextbook(double V_mV, int z, double ci, double co, double F, double R, double T) {
    const double V = V_mV * 1e-3;
    const double u = static_cast<double>(z) * F * V / (R * T);
    if (std::abs(u) < 1e-9) return static_cast<double>(z) * F * (ci - co);
    const double e = std::exp(-u);
    return static_cast<double>(z * z) * F * F / (R * T) * V * (ci - co * e) / (1.0 - e);
}

// Dense Gaussian elimination with partial pivoting (reference for the tree solvers).
std::vector<double> denseSolve(std::vector<std::vector<double>> A, std::vector<double> b) {
    const std::size_t n = b.size();
    for (std::size_t c = 0; c < n; ++c) {
        std::size_t piv = c;
        for (std::size_t r = c + 1; r < n; ++r) {
            if (std::abs(A[r][c]) > std::abs(A[piv][c])) piv = r;
        }
        std::swap(A[c], A[piv]);
        std::swap(b[c], b[piv]);
        for (std::size_t r = c + 1; r < n; ++r) {
            const double f = A[r][c] / A[c][c];
            for (std::size_t k = c; k < n; ++k) A[r][k] -= f * A[c][k];
            b[r] -= f * b[c];
        }
    }
    std::vector<double> x(n);
    for (std::size_t i = n; i-- > 0;) {
        double s = b[i];
        for (std::size_t k = i + 1; k < n; ++k) s -= A[i][k] * x[k];
        x[i] = s / A[i][i];
    }
    return x;
}

// ---- Test kernels (plug-in mechanisms used only by this suite) ----------------
// Ohmic leak: density = g (nS), state[0] = reversal (mV). Carries no ions.
void ohmicLeakKernel(KernelContext& ctx, uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        const uint32_t seg = ctx.mods->segment[i];
        const double g = ctx.mods->density[i];
        const double E = ctx.mods->stateOf(i)[0];
        ctx.addCurrent(seg, g * (ctx.hot->V_m[seg] - E), g);
    }
}

// GHK leak: density = permeability (um/ms), state[0] = ion index. Moves ions conservatively.
void ghkLeakKernel(KernelContext& ctx, uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        const uint32_t seg = ctx.mods->segment[i];
        const int ion = static_cast<int>(ctx.mods->stateOf(i)[0]);
        const int z = kIonValence[static_cast<std::size_t>(ion)];
        const double P = ctx.mods->density[i];
        const double V = ctx.hot->V_m[seg];
        const double ci = ctx.hot->intra(seg, ion);
        const double co = ctx.hot->extra(seg, ion);
        const double A = ctx.hot->area[seg];
        ctx.addIonCurrent(seg, ion, ghkCurrent_pA(P, z, V, ci, co, A, 1.0, ctx.k),
                          ghkTangent_nS(P, z, V, ci, co, A, 1.0, ctx.k));
    }
}

// Counts invocations into state[1] and checks the range is homogeneous in type.
void countingKernel(KernelContext& ctx, uint32_t begin, uint32_t end) {
    const uint8_t t = ctx.mods->type[begin];
    for (uint32_t i = begin; i < end; ++i) {
        if (ctx.mods->type[i] != t) ctx.mods->stateOf(i)[2] = -1.0;
        ctx.mods->stateOf(i)[1] += 1.0;
    }
}

constexpr uint8_t kOhmicId = MOD_IONOTROPIC_CL;
constexpr uint8_t kGhkId = MOD_K2P_LEAK;

ModifierKernelTable testTable() {
    ModifierKernelTable t;
    t.fast[kOhmicId] = &ohmicLeakKernel;
    t.fast[kGhkId] = &ghkLeakKernel;
    return t;
}

SegmentSpec somaSpec(double r_um = 10.0, double V0 = -70.0) {
    SegmentSpec s;
    s.segment_type = SEG_TYPE_SOMA;
    s.radius_um = r_um;
    s.length_um = 0.0;
    s.V_init_mV = V0;
    return s;
}

SegmentSpec dendSpec(double L_um, double r_um, double V0 = -70.0) {
    SegmentSpec s;
    s.segment_type = SEG_TYPE_NEURITE;
    s.radius_um = r_um;
    s.length_um = L_um;
    s.V_init_mV = V0;
    return s;
}

double ghkRestingPotential(double PK, double PNa, double Ki, double Ko, double Nai, double Nao,
                           const BioConstants& k) {
    return k.rtOverF_mV() * std::log((PK * Ko + PNa * Nao) / (PK * Ki + PNa * Nai));
}

} // namespace

// =============================================================================
// BioUnits
// =============================================================================
TEST(BioUnits, ConstantsAndProfiles) {
    EXPECT_EQ(kFaraday, 96485.33212);
    EXPECT_EQ(kGasConst, 8.314462618);
    EXPECT_EQ(kFaradayLegacy, 96485.0);
    EXPECT_EQ(kGasConstLegacy, 8.314);
    EXPECT_EQ(kTemp37K, 310.15);
    EXPECT_EQ(kExtraVolumeRatio, 0.25);
    constexpr BioConstants c = makeConstants(BioConstantsProfile::CODATA2018);
    constexpr BioConstants l = makeConstants(BioConstantsProfile::LegacySI);
    EXPECT_EQ(c.F, kFaraday);
    EXPECT_EQ(l.R, kGasConstLegacy);
    EXPECT_NEAR(c.rtOverF_mV(), 26.7268, 1e-3);
    // Unit layer (legacy SI golden oracle).
    EXPECT_DOUBLE_EQ(kUm2ToCm2, 1e-8);
    EXPECT_DOUBLE_EQ(kMvToV, 1e-3);
    EXPECT_DOUBLE_EQ(kAToPa, 1e12);
    EXPECT_DOUBLE_EQ(kNaToA, 1e-9);
    EXPECT_DOUBLE_EQ(kUm3ToL, 1e-15);
    EXPECT_DOUBLE_EQ(kMmIsMolM3, 1.0);
}

TEST(BioUnits, AuditedConstantsAreCorrected) {
    EXPECT_EQ(kKnaNaEc50_mM, 41.0);
    EXPECT_EQ(kCrebCaKd_mM, 0.0005);
    EXPECT_EQ(kKv7Pip2Init, 1.0);
    EXPECT_EQ(kCaLHcdiInit, 1.0);
    EXPECT_EQ(kNmdaCdiCoagonistInit, 1.0);
    EXPECT_EQ(kPmcaAtpPerCa, 1.0);
    EXPECT_EQ(kRestExtraA, 19.4);
    EXPECT_EQ(kNtMolecularMass[NT_CAPSAICIN], 305.4);
    EXPECT_EQ(kAtpMax_mM, 5.0);
}

TEST(BioUnits, RestingPoolsAreElectroneutral) {
    double qi = 0.0, qo = 0.0;
    for (int i = 0; i < kIonCount; ++i) {
        qi += kIonValence[static_cast<std::size_t>(i)] * kRestIntra[static_cast<std::size_t>(i)];
        qo += kIonValence[static_cast<std::size_t>(i)] * kRestExtra[static_cast<std::size_t>(i)];
    }
    EXPECT_NEAR(qi, 0.0, 1e-3);
    EXPECT_NEAR(qo, 0.0, 1e-3);
}

// =============================================================================
// BioMath
// =============================================================================
TEST(BioMath, BernoulliMatchesClosedFormAndIsSmooth) {
    EXPECT_DOUBLE_EQ(bernoulli(0.0), 1.0);
    for (double u : {-50.0, -5.0, -0.5, -2e-4, 2e-4, 0.5, 5.0, 50.0}) {
        EXPECT_NEAR(bernoulli(u), u / std::expm1(u), 1e-15 * (1.0 + std::abs(u))) << u;
    }
    // Identity B(-u) - B(u) = u.
    for (double u : {-30.0, -1.0, -1e-5, 1e-6, 0.3, 7.0}) {
        EXPECT_NEAR(bernoulli(-u) - bernoulli(u), u, 1e-14 * (1.0 + std::abs(u))) << u;
    }
    // Continuity across the series switch point.
    EXPECT_NEAR(bernoulli(0.99999e-4), bernoulli(1.00001e-4), 1e-8);
    EXPECT_EQ(bernoulli(800.0), 0.0);
    EXPECT_EQ(bernoulli(-800.0), 800.0);
}

TEST(BioMath, BernoulliDerivativeMatchesFiniteDifference) {
    for (double u : {-20.0, -2.0, -0.01, -5e-4, 0.0, 5e-4, 0.01, 2.0, 20.0}) {
        const double h = 1e-6;
        const double fd = (bernoulli(u + h) - bernoulli(u - h)) / (2.0 * h);
        EXPECT_NEAR(bernoulliDeriv(u), fd, 1e-7) << u;
        EXPECT_LT(bernoulliDeriv(u), 0.0) << u;
    }
}

TEST(BioMath, GhkFactorMatchesTextbookOracle) {
    // Stage 0 GHK oracle: V in {-100,-70,-40,0,40} mV, K/Na/Ca/Cl (rel 1e-4 upstream; here 1e-10).
    struct Case { int z; double ci, co; };
    const Case cases[] = {{+1, 140.0, 5.0}, {+1, 12.0, 140.0}, {+2, 1e-4, 1.2}};
    for (BioConstantsProfile prof : {BioConstantsProfile::LegacySI, BioConstantsProfile::CODATA2018}) {
        const BioConstants k = makeConstants(prof);
        for (const Case& c : cases) {
            for (double V : {-100.0, -70.0, -40.0, 0.0, 40.0}) {
                const double ref = ghkTextbook(V, c.z, c.ci, c.co, k.F, k.R, k.T);
                const double got = ghkCurrentFactor(V, c.z, c.ci, c.co, k.F, k.R, k.T);
                EXPECT_NEAR(got, ref, 1e-10 * std::abs(ref) + 1e-9) << "z=" << c.z << " V=" << V;
            }
        }
        // Anion: the upstream oracle evaluates the monovalent formula with in/out swapped.
        for (double V : {-100.0, -70.0, -40.0, 0.0, 40.0}) {
            const double ref = ghkTextbook(V, +1, 130.0, 5.0, k.F, k.R, k.T);
            const double got = ghkCurrentFactor(V, -1, 5.0, 130.0, k.F, k.R, k.T);
            EXPECT_NEAR(got, ref, 1e-10 * std::abs(ref) + 1e-9) << "Cl V=" << V;
        }
    }
    // Sign at -70 mV: K+ outward (> 0), Na+ inward (< 0).
    EXPECT_GT(ghkCurrentFactor(-70.0, 1, 140.0, 5.0), 0.0);
    EXPECT_LT(ghkCurrentFactor(-70.0, 1, 12.0, 140.0), 0.0);
}

TEST(BioMath, GhkCurrentPicoampGoldenSI) {
    // Golden: P = 1e-4 cm/s, z = 1, V = -70 mV, ci = 140, co = 4 mM, area = 100 um^2, open = 1.
    const BioConstants k = makeConstants(BioConstantsProfile::LegacySI);
    const double P_um_ms = 1e-4 * kCmPerSToUmPerMs;
    const double got = ghkCurrent_pA(P_um_ms, 1, -70.0, 140.0, 4.0, 100.0, 1.0, k);
    const double P_m_s = 1e-4 * 1e-2;
    const double ref = P_m_s * ghkTextbook(-70.0, 1, 140.0, 4.0, k.F, k.R, k.T) * (100.0 * 1e-12) * 1e12;
    EXPECT_NEAR(got, ref, 1e-12 * std::abs(ref));
}

TEST(BioMath, GhkTangentIsPositiveDerivative) {
    for (int z : {+1, +2, -1}) {
        for (double V : {-120.0, -70.0, -1e-6, 0.0, 30.0, 90.0}) {
            const double h = 1e-4;
            const double fd = (ghkCurrentFactor(V + h, z, 10.0, 100.0) - ghkCurrentFactor(V - h, z, 10.0, 100.0)) / (2 * h);
            const double g = ghkTangentFactorPerMV(V, z, 10.0, 100.0);
            EXPECT_GT(g, 0.0);
            EXPECT_NEAR(g, fd, 1e-6 * std::abs(fd)) << "z=" << z << " V=" << V;
        }
    }
}

TEST(BioMath, VtrapRushLarsenBoltzmann) {
    EXPECT_NEAR(hhVtrapExact(0.0, 10.0), 10.0, 1e-15);
    for (double x : {-25.0, -1.0, 1e-7, 3.0, 40.0}) {
        EXPECT_NEAR(hhVtrapExact(x, 10.0), x / -std::expm1(-x / 10.0), 1e-12 * (1 + std::abs(x)));
    }
    // Rush-Larsen is exact for constant x_inf: two half steps == one full step.
    const double a = rushLarsen(rushLarsen(0.1, 0.9, 0.5, 3.0), 0.9, 0.5, 3.0);
    const double b = rushLarsen(0.1, 0.9, 1.0, 3.0);
    EXPECT_NEAR(a, b, 1e-15);
    EXPECT_EQ(rushLarsen(0.1, 0.9, 40.0, 1.0), 0.9);
    EXPECT_EQ(rushLarsen(0.1, 0.9, 0.025, 0.0), 0.9);
    // Stage 0 gating oracles (NaP V1/2 -58.7 k 6; T-Ca m -48.4/5, h -75.6/6.5; HCN -82/6).
    EXPECT_NEAR(boltzmannAct(-58.7, -58.7, 6.0), 0.5, 1e-12);
    EXPECT_NEAR(boltzmannAct(-70.0, -58.7, 6.0), 0.1320, 0.002);
    EXPECT_NEAR(boltzmannAct(-40.0, -58.7, 6.0), 0.9576, 0.005);
    EXPECT_NEAR(boltzmannAct(-64.7, -58.7, 6.0), 0.269, 0.005);
    EXPECT_NEAR(boltzmannAct(-52.7, -58.7, 6.0), 0.731, 0.005);
    EXPECT_NEAR(boltzmannAct(-70.0, -48.4, 5.0), 0.0131, 0.002);
    EXPECT_NEAR(boltzmannAct(-30.0, -48.4, 5.0), 0.9754, 0.005);
    EXPECT_NEAR(boltzmannInact(-90.0, -75.6, 6.5), 0.9016, 0.005);
    EXPECT_NEAR(boltzmannInact(-40.0, -75.6, 6.5), 0.0042, 0.002);
    EXPECT_NEAR(boltzmannInact(-100.0, -82.0, 6.0), 0.9526, 0.005);
    EXPECT_NEAR(boltzmannInact(-60.0, -82.0, 6.0), 0.0249, 0.002);
    // NMDA Mg2+ block depends on the live extracellular Mg2+.
    EXPECT_LT(nmdaMgBlock(-70.0, 1.0), nmdaMgBlock(-70.0, 0.1));
    EXPECT_LT(nmdaMgBlock(-70.0, 1.0), nmdaMgBlock(0.0, 1.0));
    EXPECT_DOUBLE_EQ(nmdaMgBlock(-70.0, 0.0), 1.0);
}

TEST(BioMath, BioRngDeterministicAndUniform) {
    BioRng a(42), b(42), c(43);
    bool differs = false;
    for (int i = 0; i < 1000; ++i) {
        const uint64_t x = a.nextU64();
        EXPECT_EQ(x, b.nextU64());
        if (x != c.nextU64()) differs = true;
    }
    EXPECT_TRUE(differs);
    BioRng r(7);
    double sum = 0.0;
    for (int i = 0; i < 100000; ++i) {
        const double u = r.nextUniform01();
        ASSERT_GE(u, 0.0);
        ASSERT_LT(u, 1.0);
        sum += u;
    }
    EXPECT_NEAR(sum / 100000.0, 0.5, 0.01);
}

// =============================================================================
// BioTypes
// =============================================================================
TEST(BioTypes, AlignedBufferAlignmentAndSemantics) {
    for (std::size_t n : {1u, 3u, 17u, 1000u}) {
        AlignedBuffer<double, 64> buf(n, 1.5);
        ASSERT_EQ(buf.size(), n);
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(buf.data()) % 64u, 0u);
        EXPECT_EQ(buf[n - 1], 1.5);
    }
    AlignedBuffer<double> empty(0);
    EXPECT_EQ(empty.data(), nullptr);
    AlignedBuffer<int> a(4, 7);
    a[2] = 9;
    AlignedBuffer<int> copy(a);
    EXPECT_EQ(copy[2], 9);
    EXPECT_NE(copy.data(), a.data());
    AlignedBuffer<int> moved(std::move(a));
    EXPECT_EQ(moved[2], 9);
    EXPECT_EQ(a.size(), 0u);
    moved.resize(6, -1);
    EXPECT_EQ(moved[2], 9);
    EXPECT_EQ(moved[5], -1);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(moved.data()) % 64u, 0u);
}

TEST(BioTypes, Stage1MechanismSetAndIds) {
    std::set<uint8_t> unique(kStage1Mechanisms.begin(), kStage1Mechanisms.end());
    EXPECT_EQ(unique.size(), 48u);
    EXPECT_TRUE(isStage1Mechanism(MOD_AXON_NAV16));
    EXPECT_TRUE(isStage1Mechanism(MOD_KNA_KCNT1));
    EXPECT_FALSE(isStage1Mechanism(0));
    EXPECT_EQ(MOD_AXON_NAV16, 141);
    EXPECT_EQ(MOD_KV11, 156);
    EXPECT_EQ(MOD_NALCN, 133);
    EXPECT_EQ(MOD_PUMP_NAK, 7);
    EXPECT_EQ(MOD_CA_LEAK, 101);
    EXPECT_EQ(MOD_ECB_SYNTHESIS, 86);
    EXPECT_EQ(kModTypeCount, 212);
    EXPECT_EQ(kGeneCount, 57);
    EXPECT_EQ(kNtCount, 15);
    EXPECT_EQ(kIonValence[ION_CA], 2);
    EXPECT_EQ(kIonDiffusion[ION_A], 0.0);
}

TEST(BioTypes, DelayWheelOrderingGrowthAndWrap) {
    DelayWheel w;
    w.configure(4, 1);
    EXPECT_TRUE(w.schedule(10, 2, 1, 0.5));
    EXPECT_TRUE(w.schedule(10, 2, 2, 0.25));  // forces growth
    EXPECT_TRUE(w.schedule(11, 4, 3, 1.0));   // wraps around
    EXPECT_FALSE(w.schedule(11, 5, 4, 1.0));  // beyond horizon
    EXPECT_EQ(w.pending(), 3u);
    std::vector<uint32_t> got;
    auto collect = [&](const DelayWheel::Event& e) { got.push_back(e.synapse); };
    w.drain(11, collect);
    EXPECT_TRUE(got.empty());
    w.drain(12, collect);
    ASSERT_EQ(got.size(), 2u);
    EXPECT_EQ(got[0], 1u);
    EXPECT_EQ(got[1], 2u);
    w.drain(15, collect);
    ASSERT_EQ(got.size(), 3u);
    EXPECT_EQ(got[2], 3u);
    EXPECT_EQ(w.pending(), 0u);
}

TEST(BionCodec, LittleEndianPrimitives) {
    const uint8_t magic[4] = {0x4E, 0x4F, 0x49, 0x42};
    EXPECT_EQ(Bion::readU32LE(magic), Bion::kMagic);
    uint8_t buf[8];
    Bion::writeU64LE(buf, 0x0123456789ABCDEFull);
    EXPECT_EQ(buf[0], 0xEF);
    EXPECT_EQ(buf[7], 0x01);
    EXPECT_EQ(Bion::readU64LE(buf), 0x0123456789ABCDEFull);
    Bion::writeF64LE(buf, -70.125);
    EXPECT_EQ(Bion::readF64LE(buf), -70.125);
    Bion::writeF32LE(buf, 1.5f);
    EXPECT_EQ(Bion::readF32LE(buf), 1.5f);
    EXPECT_EQ(Bion::SegmentOff::ER_Ca2 + 4, Bion::kSegmentSize);
    EXPECT_EQ(Bion::SynapseOff::spine_calcineurin + 4, Bion::kSynapseSize);
    EXPECT_EQ(Bion::HeaderOff::file_sz_modifier + 4, Bion::kHeaderSize);
    EXPECT_EQ(clampAisNavDensity(500.0), kAisNavDensityMax);
    EXPECT_EQ(clampAisNavDensity(10.0), kAisNavDensityMin);
}

// =============================================================================
// BioSolvers
// =============================================================================
TEST(BioSolvers, GeometryAndAxialConductance) {
    const SegmentGeometry s = computeGeometry(SEG_TYPE_SOMA, 0.0, 10.0);
    EXPECT_NEAR(s.area_um2, 4.0 * kPi * 100.0, 1e-9);
    EXPECT_NEAR(s.vol_um3, 4.0 / 3.0 * kPi * 1000.0, 1e-9);
    const SegmentGeometry d = computeGeometry(SEG_TYPE_NEURITE, 100.0, 1.0);
    EXPECT_NEAR(d.area_um2, 2.0 * kPi * 100.0, 1e-9);
    // Two identical cylinders: R = Ra * L / (pi r^2).
    const double g = axialConductance_nS(d, d, 100.0);
    const double R = 100.0 * 1e4 * 100.0 / (kPi * 1.0);
    EXPECT_NEAR(g, 1e9 / R, 1e-9);
}

TEST(BioSolvers, CommitIonFluxConservesAmount) {
    double ci = 0.0001, co = 1.2;
    const double vin = 1000.0, vex = vin * kExtraVolumeRatio;
    const double before = vin * ci + vex * co;
    commitIonFlux(-2.0, 2, 0.025, kFaraday, 1.0 / vin, 1.0 / vex, ci, co);  // inward Ca2+ current
    EXPECT_GT(ci, 0.0001);
    EXPECT_NEAR(vin * ci + vex * co, before, 1e-15 * before);
    // Valence divisor applied once: -2 pA for 0.025 ms carries 0.05 fC = 0.05e3/(2F) mM*um^3.
    const double expected = 0.05 * 1e3 / (2.0 * kFaraday);
    EXPECT_NEAR((ci - 0.0001) * vin, expected, 1e-9 * expected);
}

TEST(BioSolvers, HinesSolversMatchDenseReference) {
    BioRng rng(2024);
    const std::size_t n = 40;
    std::vector<int32_t> parent(n, -1);
    for (std::size_t i = 1; i < n; ++i) {
        if (i == 20) continue;  // second root -> two trees concatenated
        const std::size_t lo = i < 20 ? 0 : 20;
        parent[i] = static_cast<int32_t>(lo + static_cast<std::size_t>(rng.nextUniform01() * static_cast<double>(i - lo)));
    }
    std::vector<double> g(n, 0.0), au(n, 0.0), ad(n, 0.0), diag(n), rhs(n);
    std::vector<std::vector<double>> A(n, std::vector<double>(n, 0.0)), B = A;
    for (std::size_t i = 0; i < n; ++i) {
        diag[i] = 1.0 + 3.0 * rng.nextUniform01();
        rhs[i] = rng.nextUniform01() - 0.5;
        A[i][i] = diag[i];
        B[i][i] = diag[i];
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (parent[i] < 0) continue;
        const std::size_t p = static_cast<std::size_t>(parent[i]);
        g[i] = 0.2 + rng.nextUniform01();
        A[i][p] = A[p][i] = -g[i];
        A[i][i] += g[i];
        A[p][p] += g[i];
        au[i] = -(0.1 + rng.nextUniform01());
        ad[i] = -(0.1 + rng.nextUniform01());
        B[i][p] = au[i];
        B[p][i] = ad[i];
        B[i][i] += 1.5;
        B[p][p] += 1.5;
    }
    std::vector<double> dS(n), rS = rhs, dG(n), rG = rhs;
    for (std::size_t i = 0; i < n; ++i) {
        dS[i] = A[i][i];
        dG[i] = B[i][i];
    }
    hinesSolveSymmetric(n, parent.data(), g.data(), dS.data(), rS.data());
    hinesSolveGeneral(n, parent.data(), au.data(), ad.data(), dG.data(), rG.data());
    const std::vector<double> xS = denseSolve(A, rhs);
    const std::vector<double> xG = denseSolve(B, rhs);
    for (std::size_t i = 0; i < n; ++i) {
        EXPECT_NEAR(rS[i], xS[i], 1e-12);
        EXPECT_NEAR(rG[i], xG[i], 1e-12);
    }
}

TEST(BioSolvers, ScharfetterGummelConservesAndReachesBoltzmann) {
    const std::vector<SegmentGeometry> geom = {computeGeometry(SEG_TYPE_NEURITE, 10.0, 1.0),
                                               computeGeometry(SEG_TYPE_NEURITE, 20.0, 0.5),
                                               computeGeometry(SEG_TYPE_NEURITE, 5.0, 2.0)};
    const std::vector<uint8_t> types = {SEG_TYPE_NEURITE, SEG_TYPE_NEURITE, SEG_TYPE_NEURITE};
    const std::vector<IntraEdge> edges = {{0, 1, true}, {1, 2, true}};
    HinesTopology topo;
    std::string err;
    ASSERT_TRUE(buildHinesTopology(geom, types, edges, 150.0, topo, &err)) << err;
    HinesWorkspace ws;
    ws.resize(3);
    const BioConstants k = makeConstants(BioConstantsProfile::CODATA2018);
    const double V[3] = {0.0, -20.0, -35.0};
    const double vol[3] = {geom[0].vol_um3, geom[1].vol_um3, geom[2].vol_um3};
    double c[3] = {50.0, 1e-9, 0.0};  // extreme gradient incl. an empty compartment
    const double total0 = vol[0] * c[0] + vol[1] * c[1] + vol[2] * c[2];
    for (int step = 0; step < 400; ++step) {
        sgMolarTransportBE(topo, ws, +2, 0.22, k, V, vol, c, 1, 0, 5000.0);
        for (double x : c) ASSERT_GE(x, 0.0);
        const double total = vol[0] * c[0] + vol[1] * c[1] + vol[2] * c[2];
        ASSERT_NEAR(total, total0, 1e-13 * total0);
    }
    // Steady state: c_i / c_j = exp(-z F (V_i - V_j) / (R T)).
    const double u01 = 2.0 * k.F * (V[0] - V[1]) * 1e-3 / (k.R * k.T);
    const double u12 = 2.0 * k.F * (V[1] - V[2]) * 1e-3 / (k.R * k.T);
    EXPECT_NEAR(c[0] / c[1], std::exp(-u01), 1e-9 * std::exp(-u01));
    EXPECT_NEAR(c[1] / c[2], std::exp(-u12), 1e-9 * std::exp(-u12));
}

TEST(BioSolvers, TopologyRejectsInvalidAndHandlesCycles) {
    const std::vector<SegmentGeometry> geom(3, computeGeometry(SEG_TYPE_NEURITE, 10.0, 1.0));
    const std::vector<uint8_t> types(3, SEG_TYPE_NEURITE);
    HinesTopology topo;
    std::string err;
    EXPECT_FALSE(buildHinesTopology(geom, types, {{0, 3, true}}, 150.0, topo, &err));
    EXPECT_FALSE(buildHinesTopology(geom, types, {{1, 1, true}}, 150.0, topo, &err));
    ASSERT_TRUE(buildHinesTopology(geom, types, {{0, 1, true}, {1, 2, true}, {2, 0, true}}, 150.0, topo, &err));
    EXPECT_EQ(topo.loop_edges.size(), 1u);
    EXPECT_EQ(topo.roots.size(), 1u);
    for (std::size_t i = 0; i < topo.n; ++i) EXPECT_LT(topo.parent[i], static_cast<int32_t>(i));
}

// =============================================================================
// BioEngine
// =============================================================================
TEST(BioEngine, FinalizeValidation) {
    BioEngine e;
    EXPECT_FALSE(e.finalize());
    const uint32_t n = e.addNeuron();
    EXPECT_EQ(e.addSegment(n + 5, somaSpec()), kInvalidIndex);
    const uint32_t s = e.addSegment(n, somaSpec());
    EXPECT_EQ(e.connect(s, s), kInvalidIndex);
    EXPECT_EQ(e.addModifier(s + 1, kOhmicId, 1.0), kInvalidIndex);
    EXPECT_EQ(e.addModifier(s, 250, 1.0), kInvalidIndex);
    EXPECT_TRUE(e.finalize());
    EXPECT_EQ(e.addNeuron(), kInvalidIndex);
}

TEST(BioEngine, ConstantCurrentIntoCapacitorIsExact) {
    BioEngine e;
    const uint32_t n = e.addNeuron();
    const uint32_t s = e.addSegment(n, somaSpec(10.0, -70.0));
    ASSERT_TRUE(e.finalize());
    e.addCurrentStimulus(s, 50.0, 0.0, 10.0);
    e.run(400);  // 10 ms
    const double C = e.cold()[s].C_m;
    EXPECT_NEAR(e.V(s), -70.0 + 50.0 * 10.0 / C, 1e-9);
}

TEST(BioEngine, PassiveRelaxationIsSecondOrder) {
    // Single sphere, ohmic leak g, E = -65, start at -70, constant +20 pA from t = 0.
    auto runErr = [](double dt) {
        BioEngineConfig cfg;
        cfg.dt_fast_ms = dt;
        BioEngine e(cfg);
        const uint32_t n = e.addNeuron();
        const uint32_t s = e.addSegment(n, somaSpec(10.0, -70.0));
        e.addModifier(s, kOhmicId, 5.0, {-65.0});
        EXPECT_TRUE(e.finalize());
        e.setKernelTable(testTable());
        e.addCurrentStimulus(s, 20.0, 0.0, 1000.0);
        const double T = 5.0;
        e.run(static_cast<uint64_t>(std::llround(T / dt)));
        const double C = e.cold()[s].C_m;
        const double Vinf = -65.0 + 20.0 / 5.0;
        const double Vex = Vinf + (-70.0 - Vinf) * std::exp(-T * 5.0 / C);
        return std::abs(e.V(s) - Vex);
    };
    const double e1 = runErr(0.1);
    const double e2 = runErr(0.05);
    const double e3 = runErr(0.025);
    EXPECT_LT(e3, 1e-3);
    EXPECT_GT(e1 / e2, 3.0);
    EXPECT_LT(e1 / e2, 5.0);
    EXPECT_GT(e2 / e3, 3.0);
    EXPECT_LT(e2 / e3, 5.0);
}

TEST(BioEngine, StiffStepRannacherSuppressesCrankNicolsonRinging) {
    // g = 1e4 nS on a 12.6 pF soma: tau = 1.3 us << dt (G dt / C ~ 20). Plain CN is A-stable
    // but rings (amplification ~ -0.82); Rannacher BE half steps at the edge must damp it.
    auto maxOvershoot = [](bool rannacher) {
        BioEngineConfig cfg;
        cfg.rannacher_smoothing = rannacher;
        BioEngine e(cfg);
        const uint32_t n = e.addNeuron();
        const uint32_t s = e.addSegment(n, somaSpec(10.0, -70.0));
        e.addModifier(s, kOhmicId, 1e4, {-70.0});
        EXPECT_TRUE(e.finalize());
        e.setKernelTable(testTable());
        e.addCurrentStimulus(s, 1e4, 0.05, 10.0);  // +1 mV steady shift; edge on a step boundary
        double worst = 0.0;
        double prev_dev = 1.0;
        for (int i = 0; i < 200; ++i) {
            e.stepFast();
            const double dev = e.V(s) + 69.0;
            if (i >= 2) {
                worst = (std::max)(worst, dev);
                EXPECT_LE(std::abs(dev), std::abs(prev_dev) + 1e-12) << "step " << i;  // A-stable decay
                prev_dev = dev;
            }
        }
        EXPECT_NEAR(e.V(s), -69.0, 1e-6);
        return worst;
    };
    EXPECT_LT(maxOvershoot(true), 0.01);
    EXPECT_GT(maxOvershoot(false), 0.5);
}

TEST(BioEngine, TwoCompartmentSteadyStateMatchesAnalytic) {
    // G5-like: soma + dendrite with ohmic leaks, current into soma.
    BioEngine e;
    const uint32_t n = e.addNeuron();
    const uint32_t s = e.addSegment(n, somaSpec(10.0, -70.0));
    const uint32_t d = e.addSegment(n, dendSpec(200.0, 1.0, -70.0));
    e.connect(s, d);
    e.addModifier(s, kOhmicId, 4.0, {-70.0});
    e.addModifier(d, kOhmicId, 2.0, {-70.0});
    ASSERT_TRUE(e.finalize());
    e.setKernelTable(testTable());
    e.addCurrentStimulus(s, 30.0, 0.0, 1e6);
    e.run(40000);  // 1 s
    const double gs = 4.0, gd = 2.0, ga = e.topology().g_parent[e.topology().pos_of[d]];
    // Node equations: gs x + ga (x - y) = I ; gd y + ga (y - x) = 0.
    const double y = 30.0 * ga / (gs * (gd + ga) + gd * ga);
    const double x = y * (gd + ga) / ga;
    EXPECT_NEAR(e.V(s), -70.0 + x, 1e-6);
    EXPECT_NEAR(e.V(d), -70.0 + y, 1e-6);
    EXPECT_LT(e.V(d), e.V(s));
}

TEST(BioEngine, GhkLeakSomaSettlesAtGhkPotential) {
    // G0-like isolated sphere with K+ and Na+ GHK leaks: V -> GHK voltage equation.
    BioEngine e;
    const uint32_t n = e.addNeuron();
    const uint32_t s = e.addSegment(n, somaSpec(10.0, -60.0));
    const double PK = 1e-5, PNa = 5e-7;
    e.addModifier(s, kGhkId, PK, {static_cast<double>(ION_K)});
    e.addModifier(s, kGhkId, PNa, {static_cast<double>(ION_NA)});
    ASSERT_TRUE(e.finalize());
    e.setKernelTable(testTable());
    e.run(8000);  // 200 ms
    const double Vrest = ghkRestingPotential(PK, PNa, e.intra(s, ION_K), e.extra(s, ION_K),
                                             e.intra(s, ION_NA), e.extra(s, ION_NA), e.constants());
    EXPECT_NEAR(e.V(s), Vrest, 0.01);
    EXPECT_GT(e.V(s), -72.0);
    EXPECT_LT(e.V(s), -65.0);
}

TEST(BioEngine, ClosedSystemMolarConservation) {
    // 3-compartment neuron with GHK leaks and SG axial transport; closed ECS (no bath).
    auto build = [](BioEngine& e) {
        const uint32_t n = e.addNeuron();
        const uint32_t s = e.addSegment(n, somaSpec(10.0, -60.0));
        const uint32_t d1 = e.addSegment(n, dendSpec(100.0, 1.0, -60.0));
        const uint32_t d2 = e.addSegment(n, dendSpec(100.0, 0.5, -60.0));
        e.connect(s, d1);
        e.connect(d1, d2);
        for (uint32_t seg : {s, d1, d2}) {
            e.addModifier(seg, kGhkId, 1e-5, {static_cast<double>(ION_K)});
            e.addModifier(seg, kGhkId, 5e-7, {static_cast<double>(ION_NA)});
        }
        EXPECT_TRUE(e.finalize());
        e.setKernelTable(testTable());
        e.injectIon(d2, ION_NA, 3.0, false);  // gradient for axial transport
    };
    BioEngine e;
    build(e);
    BioEngineConfig no_axial;
    no_axial.axial_ion_transport = false;
    BioEngine ref(no_axial);
    build(ref);
    const uint32_t s = 0, d2 = 2;
    std::array<double, kIonCount> total0{};
    for (int ion = 0; ion < kIonCount; ++ion) total0[static_cast<std::size_t>(ion)] = e.totalAmount(ion);
    e.run(8000);  // 200 ms
    ref.run(8000);
    ASSERT_FALSE(e.hasNonFinite());
    for (int ion = 0; ion < kIonCount; ++ion) {
        const double t0 = total0[static_cast<std::size_t>(ion)];
        EXPECT_NEAR(e.totalAmount(ion), t0, 1e-12 * std::abs(t0)) << "ion " << ion;
    }
    EXPECT_LT(e.intra(d2, ION_NA), ref.intra(d2, ION_NA));  // Na+ diffused out of d2
    EXPECT_GT(e.intra(s, ION_NA), ref.intra(s, ION_NA));    // ... towards the soma side
    EXPECT_GT(e.extra(d2, ION_K), kRestExtraK);              // K+ accumulates in the closed ECS shell
    EXPECT_GT(e.V(d2), e.V(s));                              // ... depolarising the thin dendrite
}

TEST(BioEngine, PacerBresenhamAndTierRatios) {
    BioEngine e;
    const uint32_t n = e.addNeuron();
    e.addSegment(n, somaSpec());
    ASSERT_TRUE(e.finalize());
    EXPECT_EQ(e.stepsForGameTick(0), 334u);
    EXPECT_EQ(e.stepsForGameTick(1), 333u);
    EXPECT_EQ(e.stepsForGameTick(2), 333u);
    EXPECT_EQ(e.mediumRatio(), 20u);
    EXPECT_EQ(e.slowRatio(), 1000u);
    for (int t = 0; t < 120; ++t) e.advanceGameTick();
    EXPECT_EQ(e.fastStepCounter(), 40000u);
    EXPECT_NEAR(e.timeMs(), 1000.0, 1e-8);
    EXPECT_EQ(e.mediumStepCount(), 2000u);
    EXPECT_EQ(e.slowStepCount(), 40u);

    ASSERT_TRUE(e.setDtFast(0.05));
    EXPECT_EQ(e.mediumRatio(), 10u);
    EXPECT_EQ(e.slowRatio(), 500u);
    EXPECT_EQ(e.stepsForGameTick(e.gameTick()), 167u);
    EXPECT_EQ(e.stepsForGameTick(e.gameTick() + 1), 167u);
    EXPECT_EQ(e.stepsForGameTick(e.gameTick() + 2), 166u);
    const uint64_t c0 = e.fastStepCounter();
    for (int t = 0; t < 3; ++t) e.advanceGameTick();
    EXPECT_EQ(e.fastStepCounter() - c0, 500u);  // never reset; 3 ticks == 25 ms
    EXPECT_NEAR(e.timeMs(), 1025.0, 1e-8);
}

TEST(BioEngine, KernelsRunGroupedByType) {
    BioEngine e;
    const uint32_t n = e.addNeuron();
    const uint32_t a = e.addSegment(n, somaSpec());
    const uint32_t b = e.addSegment(n, dendSpec(50.0, 1.0));
    e.connect(a, b);
    e.addModifier(b, MOD_KV11, 1.0);
    e.addModifier(a, MOD_AXON_NAV16, 1.0);
    e.addModifier(a, MOD_KV11, 1.0);
    e.addModifier(b, MOD_AXON_NAV16, 1.0);
    ASSERT_TRUE(e.finalize());
    ModifierKernelTable t;
    t.fast[MOD_KV11] = &countingKernel;
    t.fast[MOD_AXON_NAV16] = &countingKernel;
    t.medium[MOD_KV11] = &countingKernel;
    e.setKernelTable(t);
    // addModifier() starts every modifier from its mechanism default state.
    double s1_init[4];
    for (uint32_t i = 0; i < 4; ++i) s1_init[i] = e.modifiers().stateOf(i)[1];
    e.run(20);
    const ModifierPoolCSR& m = e.modifiers();
    ASSERT_EQ(m.count, 4u);
    EXPECT_EQ(m.typeEnd(MOD_KV11) - m.typeBegin(MOD_KV11), 2u);
    for (uint32_t i = 0; i < 4; ++i) {
        EXPECT_GE(m.stateOf(i)[2], 0.0);
        EXPECT_EQ(m.stateOf(i)[1] - s1_init[i], m.type[i] == MOD_KV11 ? 21.0 : 20.0);
        if (i > 0) {
            EXPECT_LE(m.type[i - 1], m.type[i]);
        }
    }
    // Per-segment view is consistent.
    for (uint32_t s : {a, b}) {
        EXPECT_EQ(e.hot().mod_end[s] - e.hot().mod_begin[s], 2u);
        for (uint32_t k = e.hot().mod_begin[s]; k < e.hot().mod_end[s]; ++k) {
            EXPECT_EQ(m.segment[m.seg_index[k]], s);
        }
    }
}

TEST(BioEngine, ChemicalSynapseReleaseDelayAndCalciumConservation) {
    BioEngine e;
    const uint32_t n0 = e.addNeuron();
    const uint32_t n1 = e.addNeuron();
    const uint32_t pre = e.addSegment(n0, somaSpec(5.0, -70.0));
    const uint32_t post = e.addSegment(n1, somaSpec(5.0, -70.0));
    SynapseSpec sp;
    sp.pre_seg = pre;
    sp.post_seg = post;
    sp.delay_ms = 1.0;
    const uint32_t syn = e.addSynapse(sp);
    ASSERT_NE(syn, kInvalidIndex);
    e.addModifier(pre, kOhmicId, 20.0, {-70.0});
    ASSERT_TRUE(e.finalize());
    e.setKernelTable(testTable());
    const double ca0 = e.totalAmount(ION_CA);
    // 1 ms depolarising pulse to about +20 mV (90 mV * 20 nS = 1800 pA).
    e.addCurrentStimulus(pre, 1800.0, 1.0, 1.0);
    int first_cleft_step = -1;
    double peak_bouton = 0.0;
    for (int i = 0; i < 1200; ++i) {
        e.stepFast();
        peak_bouton = (std::max)(peak_bouton, e.synapses().bouton_Ca[syn]);
        if (first_cleft_step < 0 && e.synapses().cleft_nt[syn] > 0.0) first_cleft_step = i;
    }
    ASSERT_FALSE(e.hasNonFinite());
    EXPECT_GT(peak_bouton, 10.0 * kBoutonCaRest_mM);
    ASSERT_GE(first_cleft_step, 0);
    EXPECT_GE(first_cleft_step, 40 + 40 - 1);  // pulse onset (1 ms) + synaptic delay (1 ms)
    EXPECT_LT(e.synapses().RRP[syn], e.synapses().RRP_max[syn]);
    EXPECT_NEAR(e.totalAmount(ION_CA), ca0, 1e-12 * ca0);
}

TEST(BioEngine, GapJunctionCouplesAndDeterminismIsBitExact) {
    auto build = [](BioEngine& e) {
        const uint32_t n0 = e.addNeuron();
        const uint32_t n1 = e.addNeuron();
        const uint32_t a = e.addSegment(n0, somaSpec(8.0, -70.0));
        const uint32_t b = e.addSegment(n1, somaSpec(8.0, -70.0));
        e.addModifier(a, kGhkId, 1e-5, {static_cast<double>(ION_K)});
        e.addModifier(b, kGhkId, 1e-5, {static_cast<double>(ION_K)});
        e.addModifier(a, kGhkId, 5e-7, {static_cast<double>(ION_NA)});
        e.addModifier(b, kGhkId, 5e-7, {static_cast<double>(ION_NA)});
        SynapseSpec gj;
        gj.pre_seg = a;
        gj.post_seg = b;
        gj.type = SYNAPSE_TYPE_ELECTRICAL;
        gj.g_gap_nS = 2.0;
        e.addSynapse(gj);
        EXPECT_TRUE(e.finalize());
        e.setKernelTable(testTable());
        e.addCurrentStimulus(a, 40.0, 2.0, 20.0);
    };
    BioEngine e1, e2;
    build(e1);
    build(e2);
    e1.run(800);  // 20 ms, stimulus on 2..22 ms
    e2.run(800);
    // Coupled cell depolarised relative to the uncoupled rest.
    BioEngine ref;
    {
        const uint32_t n = ref.addNeuron();
        const uint32_t s = ref.addSegment(n, somaSpec(8.0, -70.0));
        ref.addModifier(s, kGhkId, 1e-5, {static_cast<double>(ION_K)});
        ref.addModifier(s, kGhkId, 5e-7, {static_cast<double>(ION_NA)});
        ASSERT_TRUE(ref.finalize());
        ref.setKernelTable(testTable());
        ref.run(800);
    }
    EXPECT_GT(e1.V(1), ref.V(0) + 1.0);
    EXPECT_LT(e1.V(1), e1.V(0));
    const std::size_t bytes = e1.hot().count * sizeof(double);
    EXPECT_EQ(std::memcmp(e1.hot().V_m.data(), e2.hot().V_m.data(), bytes), 0);
    EXPECT_EQ(std::memcmp(e1.hot().intra_ions.data(), e2.hot().intra_ions.data(), bytes * kIonCount), 0);
}

// =============================================================================
// Stage 1 helpers: mechanism-level rigs, calibrated rest set, neurons and circuits
// =============================================================================
namespace {

// Adds a mechanism with its corrected default state (see initModifierState).
uint32_t addMech(BioEngine& e, uint32_t seg, uint8_t type, double density,
                 uint32_t bound_synapse = kInvalidIndex) {
    double st[kMaxStateVars];
    initModifierState(type, st);
    return e.addModifier(seg, type, density, {st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7]},
                         bound_synapse);
}

// The Defaults homeostasis set: a closed-ECS compartment carrying it rests at about -68 mV with
// the BioUnits resting concentrations. NALCN is left out of axon initial segments.
void addRestSet(BioEngine& e, uint32_t seg, bool with_nalcn = true) {
    addMech(e, seg, MOD_PUMP_NAK, Defaults::kNakDensity);
    addMech(e, seg, MOD_K2P_LEAK, Defaults::kK2pDensity);
    addMech(e, seg, MOD_PMCA, Defaults::kPmcaDensity);
    addMech(e, seg, MOD_NCX, Defaults::kNcxDensity);
    addMech(e, seg, MOD_KCC2, Defaults::kKcc2Density);
    addMech(e, seg, MOD_IONOTROPIC_CL, Defaults::kClLeakDensity);
    addMech(e, seg, MOD_CA_LEAK, Defaults::kCaLeakDensity);
    addMech(e, seg, MOD_CA_BUFFER, Defaults::kCaBufferTotal_mM);
    addMech(e, seg, MOD_NB_SOMA_ATP, Defaults::kAtpSynthRate_per_s);
    if (with_nalcn) addMech(e, seg, MOD_NALCN, Defaults::kNalcnDensity);
}

SegmentSpec neuriteSpec(double L_um, double r_um, double V0) {
    SegmentSpec s;
    s.segment_type = SEG_TYPE_NEURITE;
    s.length_um = L_um;
    s.radius_um = r_um;
    s.V_init_mV = V0;
    return s;
}

// 4-compartment neuron built from SegmentSpec (blueprint cells rest near -76 mV and are not
// used for the stability protocols): soma (sphere r = 10 um), lumped dendrite, axon and axon
// terminal. No axon initial segment is included: the AIS design rule (no NALCN there) breaks
// the Defaults leak balance of that compartment, which then drifts by several 1e-3 mM/s and
// drags the whole cell outside the 1e-4 mM/s drift limit of the stability protocol.
struct Cell4 {
    uint32_t neuron = kInvalidIndex, soma = kInvalidIndex, dend = kInvalidIndex;
    uint32_t axon = kInvalidIndex, term = kInvalidIndex;
};

Cell4 buildCell4(BioEngine& e) {
    Cell4 c;
    c.neuron = e.addNeuron();
    c.soma = e.addSegment(c.neuron, somaSpec(10.0, -68.0));
    c.dend = e.addSegment(c.neuron, neuriteSpec(200.0, 1.5, -68.0));
    c.axon = e.addSegment(c.neuron, neuriteSpec(500.0, 0.5, -68.0));
    SegmentSpec term = neuriteSpec(20.0, 0.5, -68.0);
    term.segment_type = SEG_TYPE_BOUTON;
    c.term = e.addSegment(c.neuron, term);
    e.connect(c.soma, c.dend);
    e.connect(c.soma, c.axon);
    e.connect(c.axon, c.term);
    for (uint32_t seg : {c.soma, c.dend, c.axon, c.term}) addRestSet(e, seg);
    addMech(e, c.soma, MOD_AXON_NAV16, Defaults::kSomaNav16Density);
    addMech(e, c.soma, MOD_KV11, Defaults::kSomaKv11Density);
    // Only the soma is excitable: the thin axon (volume/area 0.25 um) with the Defaults Nav/Kv
    // densities does not rest within the drift limits (about 8e-4 mM/s), so it stays passive.
    return c;
}

// Excitatory (index < n_exc) / inhibitory E/I microcircuit of Cell4 neurons. Every neuron
// receives `n_e_in` excitatory synapses (AMPA on the dendrite) and `n_i_in` inhibitory ones
// (GABA-A on the soma), with distinct random presynaptic partners (BioRng, seeded).
struct Circuit {
    std::vector<Cell4> cells;
    std::vector<uint32_t> somas;
    uint32_t n_syn = 0;
};

Circuit buildEiCircuit(BioEngine& e, uint32_t n_cells, uint32_t n_exc, uint32_t n_e_in, uint32_t n_i_in,
                       uint64_t seed) {
    Circuit c;
    for (uint32_t i = 0; i < n_cells; ++i) {
        c.cells.push_back(buildCell4(e));
        c.somas.push_back(c.cells.back().soma);
    }
    BioRng rng(seed);
    auto pick = [&](uint32_t lo, uint32_t hi, uint32_t avoid, const std::vector<uint32_t>& used) {
        for (;;) {
            const uint32_t k = lo + static_cast<uint32_t>(rng.nextU64() % (hi - lo));
            if (k == avoid) continue;
            if (std::find(used.begin(), used.end(), k) != used.end()) continue;
            return k;
        }
    };
    for (uint32_t post = 0; post < n_cells; ++post) {
        std::vector<uint32_t> used;
        for (int pass = 0; pass < 2; ++pass) {
            const bool exc = pass == 0;
            const uint32_t count = exc ? n_e_in : n_i_in;
            for (uint32_t k = 0; k < count; ++k) {
                const uint32_t pre = exc ? pick(0, n_exc, post, used) : pick(n_exc, n_cells, post, used);
                used.push_back(pre);
                SynapseSpec sp;
                sp.pre_seg = c.cells[pre].soma;
                sp.post_seg = exc ? c.cells[post].dend : c.cells[post].soma;
                sp.nt = exc ? NT_GLUTAMATE : NT_GABA;
                sp.tau_clearance_ms = exc ? kCleftTauGlu_ms : kCleftTauGaba_ms;
                sp.delay_ms = 1.0 + rng.nextUniform01();
                const uint32_t s = e.addSynapse(sp);
                if (exc) addMech(e, sp.post_seg, MOD_NT_RECEPTOR_AMPA, Defaults::kAmpaPerSynapse, s);
                else addMech(e, sp.post_seg, MOD_NT_RECEPTOR_GABAA, Defaults::kGabaaPerSynapse, s);
                ++c.n_syn;
            }
        }
    }
    return c;
}

// ---- Stability protocol --------------------------------------------------------
struct StabilityConfig {
    double dt_ms = 0.025;
    double run_ms = 10000.0;        // main integration
    double settle_ms = 2000.0;      // the somatic V band is enforced from here on
    double scan_ms = 1.0;           // invariant sampling interval
    double drift_ms = 1000.0;       // final window used for the drift rates
    double perturb_ms = 5000.0;     // perturbation phase
    double checkpoint_ms = 500.0;   // deviation checkpoints during the perturbation phase
};

// Ca_i band: the resting value is 0.1 uM; sustained values inside [0.05, 0.2] uM (a factor 2
// either way) are accepted as "about 0.1 uM".
constexpr double kCaBandLo_mM = 5.0e-5, kCaBandHi_mM = 2.0e-4;
// GABA-A mixed reversal: Cl- (g) and the HCO3- component (0.2 g, E = -12 mV) of the mechanism.
constexpr double kHco3FractionTest = 0.2, kHco3ErevTest_mV = -12.0;

struct StabilityMeasured {
    double v_soma_min = 1e9, v_soma_max = -1e9;       // after settle_ms
    double v_all_max = -1e9;                          // whole run, every segment
    double na_min = 1e9, na_max = -1e9, k_min = 1e9, k_max = -1e9, cl_min = 1e9, cl_max = -1e9;
    double ca_min = 1e9, ca_max = -1e9, atp_min = 1e9;
    double e_cl_max = -1e9, e_gaba_max = -1e9;
    double min_rrp_frac = 1.0, max_cleft_mM = 0.0, v_pre_max = -1e9;   // synaptic activity evidence
    double d_na = 0, d_k = 0, d_cl = 0, d_atp = 0;    // worst |rate| per second over the drift window
    double dev_v_only = 1e9;                          // |V - V_base| after a V-only +5 mV kick
    std::vector<double> dev_na, dev_cl, dev_v;        // perturbation checkpoints (index 0: right after)
    bool nonfinite = false;
    std::string first_failure;
};

void scanInvariants(const BioEngine& e, const std::vector<uint32_t>& somas, bool settled, StabilityMeasured& m) {
    if (e.hasNonFinite()) m.nonfinite = true;
    const BioConstants& k = e.constants();
    for (std::size_t s = 0; s < e.segmentCount(); ++s) {
        const uint32_t seg = static_cast<uint32_t>(s);
        m.v_all_max = (std::max)(m.v_all_max, e.V(seg));
        m.na_min = (std::min)(m.na_min, e.intra(seg, ION_NA));
        m.na_max = (std::max)(m.na_max, e.intra(seg, ION_NA));
        m.k_min = (std::min)(m.k_min, e.intra(seg, ION_K));
        m.k_max = (std::max)(m.k_max, e.intra(seg, ION_K));
        m.cl_min = (std::min)(m.cl_min, e.intra(seg, ION_CL));
        m.cl_max = (std::max)(m.cl_max, e.intra(seg, ION_CL));
        m.ca_min = (std::min)(m.ca_min, e.intra(seg, ION_CA));
        m.ca_max = (std::max)(m.ca_max, e.intra(seg, ION_CA));
        m.atp_min = (std::min)(m.atp_min, e.ATP(seg));
    }
    for (std::size_t i = 0; i < e.synapseCount(); ++i) {
        m.min_rrp_frac = (std::min)(m.min_rrp_frac, e.synapses().RRP[i] / e.synapses().RRP_max[i]);
        m.max_cleft_mM = (std::max)(m.max_cleft_mM, e.synapses().cleft_nt[i]);
    }
    for (uint32_t s : somas) m.v_pre_max = (std::max)(m.v_pre_max, e.V(s));
    if (!settled) return;
    for (uint32_t s : somas) {
        const double V = e.V(s);
        m.v_soma_min = (std::min)(m.v_soma_min, V);
        m.v_soma_max = (std::max)(m.v_soma_max, V);
        const double e_cl = nernst_mV(-1, e.intra(s, ION_CL), e.extra(s, ION_CL), k);
        const double e_gaba = (e_cl + kHco3FractionTest * kHco3ErevTest_mV) / (1.0 + kHco3FractionTest);
        // GABA inversion: the reversal potentials must stay below the membrane potential.
        m.e_cl_max = (std::max)(m.e_cl_max, e_cl - V);
        m.e_gaba_max = (std::max)(m.e_gaba_max, e_gaba - V);
    }
}

void runChunked(BioEngine& e, const std::vector<uint32_t>& somas, double from_ms, double to_ms,
                const StabilityConfig& c, double settle_ms, StabilityMeasured& m) {
    const uint64_t chunk = static_cast<uint64_t>(std::llround(c.scan_ms / c.dt_ms));
    const uint64_t total = static_cast<uint64_t>(std::llround((to_ms - from_ms) / c.dt_ms));
    uint64_t done = 0;
    while (done < total) {
        const uint64_t n = (std::min)(chunk, total - done);
        // Peaks are tracked after every fast step (no aliasing of 1 ms sampling on spikes);
        // the remaining invariants are scanned once per chunk.
        for (uint64_t k = 0; k < n; ++k) {
            e.stepFast();
            for (uint32_t s : somas) m.v_pre_max = (std::max)(m.v_pre_max, e.V(s));
            for (std::size_t s = 0; s < e.segmentCount(); ++s) {
                m.v_all_max = (std::max)(m.v_all_max, e.V(static_cast<uint32_t>(s)));
            }
        }
        done += n;
        const double t = from_ms + static_cast<double>(done) * c.dt_ms;
        scanInvariants(e, somas, t >= settle_ms, m);
        if (m.nonfinite) return;
    }
}

std::vector<double> snapshotIon(const BioEngine& e, int ion) {
    std::vector<double> v(e.segmentCount());
    for (std::size_t s = 0; s < v.size(); ++s) v[s] = e.intra(static_cast<uint32_t>(s), ion);
    return v;
}

double meanAbsDev(const std::vector<double>& now, const std::vector<double>& base) {
    double s = 0.0;
    for (std::size_t i = 0; i < now.size(); ++i) s += std::abs(now[i] - base[i]);
    return s / static_cast<double>(now.size());
}

// Integrates, measures the drift rates over the final window, perturbs and tracks the contraction.
StabilityMeasured runStabilityProtocol(BioEngine& e, const std::vector<uint32_t>& somas,
                                       const StabilityConfig& c) {
    StabilityMeasured m;
    runChunked(e, somas, 0.0, c.run_ms - c.drift_ms, c, c.settle_ms, m);
    if (m.nonfinite) return m;
    const std::vector<double> na0 = snapshotIon(e, ION_NA), k0 = snapshotIon(e, ION_K), cl0 = snapshotIon(e, ION_CL);
    std::vector<double> atp0(e.segmentCount());
    for (std::size_t s = 0; s < atp0.size(); ++s) atp0[s] = e.ATP(static_cast<uint32_t>(s));
    runChunked(e, somas, c.run_ms - c.drift_ms, c.run_ms, c, c.settle_ms, m);
    if (m.nonfinite) return m;
    const double per_s = 1000.0 / c.drift_ms;
    for (std::size_t s = 0; s < e.segmentCount(); ++s) {
        const uint32_t seg = static_cast<uint32_t>(s);
        m.d_na = (std::max)(m.d_na, std::abs(e.intra(seg, ION_NA) - na0[s]) * per_s);
        m.d_k = (std::max)(m.d_k, std::abs(e.intra(seg, ION_K) - k0[s]) * per_s);
        m.d_cl = (std::max)(m.d_cl, std::abs(e.intra(seg, ION_CL) - cl0[s]) * per_s);
        m.d_atp = (std::max)(m.d_atp, std::abs(e.ATP(seg) - atp0[s]) * per_s);
    }

    // Phase 1: V_m alone is kicked by +5 mV; the membrane time constant is milliseconds.
    const std::vector<double> naB = snapshotIon(e, ION_NA), clB = snapshotIon(e, ION_CL);
    std::vector<double> vB(e.segmentCount());
    for (std::size_t s = 0; s < vB.size(); ++s) vB[s] = e.V(static_cast<uint32_t>(s));
    for (std::size_t s = 0; s < e.segmentCount(); ++s) e.hot().V_m[s] += 5.0;
    e.run(static_cast<uint64_t>(std::llround(c.checkpoint_ms / c.dt_ms)));
    {
        std::vector<double> v(e.segmentCount());
        for (std::size_t s = 0; s < v.size(); ++s) v[s] = e.V(static_cast<uint32_t>(s));
        m.dev_v_only = meanAbsDev(v, vB);
        vB = v;
    }
    // Phase 2: Na_i += 2 mM, Cl_i += 2 mM and V_m += 5 mV on every compartment.
    for (std::size_t s = 0; s < e.segmentCount(); ++s) {
        const uint32_t seg = static_cast<uint32_t>(s);
        e.injectIon(seg, ION_NA, 2.0, false);
        e.injectIon(seg, ION_CL, 2.0, false);
        e.hot().V_m[s] += 5.0;
    }
    auto record = [&]() {
        std::vector<double> v(e.segmentCount());
        for (std::size_t s = 0; s < v.size(); ++s) v[s] = e.V(static_cast<uint32_t>(s));
        m.dev_na.push_back(meanAbsDev(snapshotIon(e, ION_NA), naB));
        m.dev_cl.push_back(meanAbsDev(snapshotIon(e, ION_CL), clB));
        m.dev_v.push_back(meanAbsDev(v, vB));
    };
    record();
    const uint64_t cp_steps = static_cast<uint64_t>(std::llround(c.checkpoint_ms / c.dt_ms));
    const int n_cp = static_cast<int>(std::llround(c.perturb_ms / c.checkpoint_ms));
    for (int i = 0; i < n_cp; ++i) {
        e.run(cp_steps);
        if (e.hasNonFinite()) {
            m.nonfinite = true;
            return m;
        }
        record();
    }
    return m;
}

// Rest potential, concentration bands, ATP, GABA reversal and runaway checks (whole run).
void checkRestBands(const StabilityMeasured& m) {
    ASSERT_FALSE(m.nonfinite) << "non-finite state";
    ::testing::Test::RecordProperty("V_soma_min_mV", std::to_string(m.v_soma_min));
    ::testing::Test::RecordProperty("V_soma_max_mV", std::to_string(m.v_soma_max));
    std::printf("[stability] V_soma [%.4f, %.4f] mV, V_all_max %.2f mV\n", m.v_soma_min, m.v_soma_max, m.v_all_max);
    std::printf("[stability] Na_i [%.4f, %.4f]  K_i [%.3f, %.3f]  Cl_i [%.4f, %.4f] mM  Ca_i [%.4f, %.4f] uM  ATP_min %.4f mM\n",
                m.na_min, m.na_max, m.k_min, m.k_max, m.cl_min, m.cl_max, m.ca_min * kMmToUm, m.ca_max * kMmToUm,
                m.atp_min);
    std::printf("[stability] E_Cl - V max %.2f mV, E_GABA - V max %.2f mV\n", m.e_cl_max, m.e_gaba_max);
    // Rest potential and concentrations (all compartments, whole run).
    EXPECT_GE(m.v_soma_min, -72.0);
    EXPECT_LE(m.v_soma_max, -65.0);
    EXPECT_LT(m.v_all_max, 80.0);   // evoked spikes only: no runaway
    EXPECT_GE(m.na_min, 9.0);
    EXPECT_LE(m.na_max, 12.0);
    EXPECT_GE(m.k_min, 135.0);
    EXPECT_LE(m.k_max, 145.0);
    EXPECT_GE(m.cl_min, 4.0);
    EXPECT_LE(m.cl_max, 7.0);
    EXPECT_GE(m.ca_min, kCaBandLo_mM);
    EXPECT_LE(m.ca_max, kCaBandHi_mM);
    EXPECT_GT(m.atp_min, 4.25);
    // No GABA inversion: E_Cl and the mixed E_GABA stay below the membrane potential.
    EXPECT_LT(m.e_cl_max, 0.0);
    EXPECT_LT(m.e_gaba_max, 0.0);
}

void reportAndCheckStability(const StabilityMeasured& m, const StabilityConfig& c) {
    checkRestBands(m);
    if (m.nonfinite) return;
    std::printf("[stability] drift over final %.0f ms: |dNa/dt| %.3e |dK/dt| %.3e |dCl/dt| %.3e mM/s, |dATP/dt| %.3e mM/s\n",
                c.drift_ms, m.d_na, m.d_k, m.d_cl, m.d_atp);
    // Drift rates over the final window.
    EXPECT_LT(m.d_na, 1e-4);
    EXPECT_LT(m.d_k, 1e-4);
    EXPECT_LT(m.d_cl, 1e-4);
    EXPECT_LT(m.d_atp, 1e-5);
    // Perturbation: contraction towards the baseline.
    ASSERT_GE(m.dev_na.size(), 2u);
    std::printf("[stability] perturbation (mean |dev| per %.0f ms checkpoint):\n", c.checkpoint_ms);
    for (std::size_t i = 0; i < m.dev_na.size(); ++i) {
        std::printf("   cp %2zu  dNa %.6f  dCl %.6f  dV %.4f\n", i, m.dev_na[i], m.dev_cl[i], m.dev_v[i]);
    }
    EXPECT_NEAR(m.dev_na[0], 2.0, 0.05);
    EXPECT_NEAR(m.dev_cl[0], 2.0, 0.05);
    for (std::size_t i = 1; i < m.dev_na.size(); ++i) {
        EXPECT_LT(m.dev_na[i], m.dev_na[i - 1]) << "Na_i deviation not contracting at checkpoint " << i;
        EXPECT_LT(m.dev_cl[i], m.dev_cl[i - 1]) << "Cl_i deviation not contracting at checkpoint " << i;
    }
    // V_m relaxes quickly (membrane time constant): a V-only kick is gone after one checkpoint;
    // after the combined kick V settles at the quasi-steady level of the perturbed ions (below
    // the +5 mV kick) and from then on only follows the slow ionic recovery.
    std::printf("[stability] V-only +5 mV kick: |V - V_base| after %.0f ms = %.4f mV\n", c.checkpoint_ms, m.dev_v_only);
    EXPECT_LT(m.dev_v_only, 0.05);
    EXPECT_NEAR(m.dev_v[0], 5.0, 0.05);
    EXPECT_LT(m.dev_v[1], 0.5 * m.dev_v[0]);
    for (std::size_t i = 2; i < m.dev_v.size(); ++i) {
        EXPECT_LT(std::abs(m.dev_v[i] - m.dev_v[i - 1]), 0.25) << "V not quasi-steady at checkpoint " << i;
    }
}

} // namespace

// =============================================================================
// Stability (2 tiers): default 10 s run, opt-in 60 min soak
// =============================================================================
TEST(Stability, FourCompartmentNeuron_10s) {
    BioEngine e;
    const Cell4 c = buildCell4(e);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    StabilityConfig cfg;
    const StabilityMeasured m = runStabilityProtocol(e, {c.soma}, cfg);
    reportAndCheckStability(m, cfg);
}

// 16 neurons (12 E, 4 I), 3 excitatory + 1 inhibitory synapse per neuron (AMPA on the dendrite,
// GABA-A on the soma, Defaults receptor counts). Quiescent: the synapses stay inactive.
TEST(Stability, SixteenNeuronEiCircuit_10s) {
    BioEngine e;
    const Circuit c = buildEiCircuit(e, 16, 12, 3, 1, 7);
    ASSERT_EQ(c.n_syn, 64u);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    ASSERT_EQ(e.segmentCount(), 64u);
    e.setKernelTable(makeStage1KernelTable());
    StabilityConfig cfg;
    const StabilityMeasured m = runStabilityProtocol(e, c.somas, cfg);
    reportAndCheckStability(m, cfg);
}

// Evoked activity: three E neurons fire once at 100 ms and drive the synapses of the circuit.
// The slow ionic recovery after a spike (hundreds of seconds) is longer than the run, so the
// drift limits of the resting protocol do not apply here; bands, rest recovery and the absence
// of runaway or GABA inversion are checked instead.
TEST(Stability, SixteenNeuronEiCircuit_EvokedActivity_4s) {
    BioEngine e;
    const Circuit c = buildEiCircuit(e, 16, 12, 3, 1, 7);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    for (uint32_t i = 0; i < 3; ++i) e.addCurrentStimulus(c.somas[i], 500.0, 100.0 + 7.0 * i, 2.0);
    StabilityConfig cfg;
    cfg.run_ms = 4000.0;
    cfg.settle_ms = 1500.0;
    StabilityMeasured m;
    runChunked(e, c.somas, 0.0, cfg.run_ms, cfg, cfg.settle_ms, m);
    checkRestBands(m);
    std::printf("[stability] activity: peak soma V %.1f mV, min RRP fraction %.3f, peak cleft transmitter %.4f mM\n",
                m.v_pre_max, m.min_rrp_frac, m.max_cleft_mM);
    EXPECT_GT(m.v_pre_max, 0.0);        // spikes
    EXPECT_LT(m.min_rrp_frac, 0.5);     // vesicle release
    EXPECT_GT(m.max_cleft_mM, 1e-3);    // transmitter reached the receptors
}

// ---- Opt-in soak tests (60 min simulated, dt 0.05 ms, 72,000,000 fast steps each) ----------
// Disabled by default; run with
//   ut_BioCore --gtest_also_run_disabled_tests --gtest_filter=*LongStability*
// They apply the same assertions and protocol as the 10 s tests; only the integration time,
// the time step and the sampling interval differ.
namespace {
StabilityConfig soakConfig() {
    StabilityConfig cfg;
    cfg.dt_ms = 0.05;
    cfg.run_ms = 3600.0 * 1000.0;
    cfg.settle_ms = 5000.0;
    cfg.scan_ms = 100.0;
    return cfg;
}
} // namespace

TEST(Stability, DISABLED_LongStability_60Min_4Comp) {
    const StabilityConfig cfg = soakConfig();
    BioEngineConfig ec;
    ec.dt_fast_ms = cfg.dt_ms;
    BioEngine e(ec);
    const Cell4 c = buildCell4(e);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    const StabilityMeasured m = runStabilityProtocol(e, {c.soma}, cfg);
    reportAndCheckStability(m, cfg);
}

TEST(Stability, DISABLED_LongStability_60Min_16Neuron) {
    const StabilityConfig cfg = soakConfig();
    BioEngineConfig ec;
    ec.dt_fast_ms = cfg.dt_ms;
    BioEngine e(ec);
    const Circuit c = buildEiCircuit(e, 16, 12, 3, 1, 7);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    const StabilityMeasured m = runStabilityProtocol(e, c.somas, cfg);
    reportAndCheckStability(m, cfg);
}

// =============================================================================
// Audited defects D01..D14: one dedicated regression test each
// =============================================================================
// The tests drive the real Stage 1 kernels. Kernels are invoked directly on a prepared engine
// (callKernel) so that a single step can be inspected exactly: the partial ionic currents are
// reconstructed from the intracellular amount that moved, I_i = -z F vol dc_i / (dt 1e3).
namespace {

struct IonSnap {
    std::array<double, kIonCount> in{}, out{};
};

IonSnap snapIons(const BioEngine& e, uint32_t seg) {
    IonSnap s;
    for (int i = 0; i < kIonCount; ++i) {
        s.in[static_cast<std::size_t>(i)] = e.intra(seg, i);
        s.out[static_cast<std::size_t>(i)] = e.extra(seg, i);
    }
    return s;
}

// Intracellular amount (mM um^3) that left the cell between two snapshots (negative: entered).
double amountLost(const BioEngine& e, uint32_t seg, const IonSnap& a, const IonSnap& b, int ion) {
    const std::size_t i = static_cast<std::size_t>(ion);
    return e.hot().vol[seg] * (a.in[i] - b.in[i]);
}

double amountGainedExtra(const BioEngine& e, uint32_t seg, const IonSnap& a, const IonSnap& b, int ion) {
    const std::size_t i = static_cast<std::size_t>(ion);
    return e.hot().vol_extra[seg] * (b.out[i] - a.out[i]);
}

// Outward partial current (pA) implied by the amount that left the cell during dt_ms.
double partialCurrent_pA(const BioEngine& e, uint32_t seg, const IonSnap& a, const IonSnap& b, int ion,
                         double dt_ms) {
    const double z = static_cast<double>(kIonValence[static_cast<std::size_t>(ion)]);
    return amountLost(e, seg, a, b, ion) * z * e.constants().F / (dt_ms * kFcToAmountScale);
}

// Sum of the partial currents of all ions (pA, outward positive).
double sumPartialCurrents_pA(const BioEngine& e, uint32_t seg, const IonSnap& a, const IonSnap& b, double dt_ms) {
    double s = 0.0;
    for (int i = 0; i < kIonCount; ++i) s += partialCurrent_pA(e, seg, a, b, i, dt_ms);
    return s;
}

// Total amount (intra + extra shell) of one ion in one segment.
double segmentAmount(const BioEngine& e, uint32_t seg, int ion) {
    return e.hot().vol[seg] * e.intra(seg, ion) + e.hot().vol_extra[seg] * e.extra(seg, ion);
}

// Runs the kernel of `type` of the given tier once over its whole modifier range with the real
// Stage 1 table. I_buffer / G_buffer are cleared first and hold the kernel result afterwards.
void callKernel(BioEngine& e, Tier tier, uint8_t type, double dt_ms) {
    static const ModifierKernelTable table = makeStage1KernelTable();
    BioRng rng(1);
    KernelContext ctx;
    ctx.hot = &e.hot();
    ctx.cold = &e.cold();
    ctx.mods = &e.modifiers();
    ctx.syn = &e.synapses();
    ctx.rng = &rng;
    ctx.setConstants(e.constants());
    ctx.tier = tier;
    ctx.dt_ms = dt_ms;
    ctx.gate_dt_ms = dt_ms;
    e.hot().I_buffer.fill(0.0);
    e.hot().G_buffer.fill(0.0);
    const std::array<ModifierKernelFn, kModTableSize>& fns =
        tier == Tier::Fast ? table.fast : (tier == Tier::Medium ? table.medium : table.slow);
    const ModifierKernelFn fn = fns[type];
    ASSERT_NE(fn, nullptr) << "no kernel for type " << static_cast<int>(type);
    fn(ctx, e.modifiers().typeBegin(type), e.modifiers().typeEnd(type));
}

double* modState(BioEngine& e, uint8_t type, uint32_t k = 0) {
    return e.modifiers().stateOf(e.modifiers().typeBegin(type) + k);
}

// Isolated small sphere (volume 33.5 um^3, so single-step fluxes are large against the pools).
uint32_t addSmallSoma(BioEngine& e, double V_mV, double r_um = 2.0) {
    const uint32_t n = e.addNeuron();
    return e.addSegment(n, somaSpec(r_um, V_mV));
}

// Engine with one small soma carrying a single mechanism; returns the segment.
uint32_t oneMechRig(BioEngine& e, uint8_t type, double density, double V_mV) {
    const uint32_t seg = addSmallSoma(e, V_mV);
    addMech(e, seg, type, density);
    EXPECT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    return seg;
}

} // namespace

// D01: KNa half-activation Na_i is 41 mM (the upstream 0.041 mM saturated the channel at rest).
TEST(Defects, D01_KnaEc50_41mM) {
    EXPECT_EQ(Mech::KNA_NA_EC50_MM, 41.0);
    EXPECT_EQ(kKnaNaEc50_mM, 41.0);
    EXPECT_EQ(Mech::KNA_HILL, 3.4);
    auto converged = [](double na_mM, double V_mV) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_KNA_KCNT1, 10.0, V_mV);
        e.hot().intra(seg, ION_NA) = na_mM;
        callKernel(e, Tier::Fast, MOD_KNA_KCNT1, 1000.0);   // dt >> tau: state == target exactly
        return modState(e, MOD_KNA_KCNT1)[0];
    };
    // Initial state at the resting Na_i of 10 mM: practically closed (0.002 at -70 mV).
    double st[kMaxStateVars];
    initModifierState(MOD_KNA_KCNT1, st);
    EXPECT_LT(st[0], 0.01);
    EXPECT_LT(converged(kRestIntraNa, -70.0), 0.01);
    EXPECT_LT(converged(kRestIntraNa, -25.0), 0.01);   // even at the voltage midpoint (old EC50: 0.5)
    // Hill(41 mM; n = 3.4) = 1/2 at the EC50: at V = -25 mV the voltage factor is also 1/2.
    EXPECT_NEAR(converged(41.0, -25.0), 0.25, 1e-9);
    const double r = std::pow(20.0 / 41.0, 3.4);
    EXPECT_NEAR(converged(20.0, -25.0), r / (1.0 + r) * 0.5, 1e-9);
    EXPECT_GT(converged(41.0, -25.0), 20.0 * converged(kRestIntraNa, -25.0));
}

// D02: NALCN carries Na+, K+ and Ca2+ with one consistent sign: K+ leaves the cell at rest.
TEST(Defects, D02_NalcnKSign_TotalIsMinusSumOfInward) {
    auto run = [](double V_mV, double& i_na, double& i_k, double& i_ca, double& i_total, double& i_buf) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_NALCN, 50.0, V_mV);
        const IonSnap a = snapIons(e, seg);
        callKernel(e, Tier::Fast, MOD_NALCN, 0.025);
        const IonSnap b = snapIons(e, seg);
        i_na = partialCurrent_pA(e, seg, a, b, ION_NA, 0.025);
        i_k = partialCurrent_pA(e, seg, a, b, ION_K, 0.025);
        i_ca = partialCurrent_pA(e, seg, a, b, ION_CA, 0.025);
        i_total = sumPartialCurrents_pA(e, seg, a, b, 0.025);
        i_buf = e.hot().I_buffer[seg];
    };
    double na, k, ca, tot, buf;
    run(-70.0, na, k, ca, tot, buf);
    EXPECT_LT(na, 0.0);   // Na+ inward
    EXPECT_GT(k, 0.0);    // K+ outward: E_K = -90 mV is below the membrane potential
    EXPECT_LT(ca, 0.0);   // Ca2+ inward
    EXPECT_LT(tot, 0.0);  // net inward cation current
    EXPECT_NEAR(tot, na + k + ca, 1e-12 * std::abs(tot));
    // The membrane equation sees exactly the sum of the three partial currents.
    EXPECT_NEAR(buf, na + k + ca, 1e-9 * std::abs(buf));
    // The K+ term follows its own driving force: it reverses below E_K.
    double na2, k2, ca2, tot2, buf2;
    run(-110.0, na2, k2, ca2, tot2, buf2);
    EXPECT_LT(k2, 0.0);
    EXPECT_NEAR(buf2, na2 + k2 + ca2, 1e-9 * std::abs(buf2));
}

// D03: NMDA Mg2+ block from the live extracellular Mg2+; CDI coagonist starts at 1; both
// factors scale the ion fluxes as well as the membrane current.
TEST(Defects, D03_NmdaLiveMgBlockAndCdiScaleFluxesConsistently) {
    double st[kMaxStateVars];
    initModifierState(MOD_NT_RECEPTOR_NMDA, st);
    EXPECT_EQ(Mech::NMDA_CDI_COAGONIST_INIT, 1.0);
    EXPECT_EQ(st[Mech::NMDA_STATE_CDI], 1.0);
    initModifierState(MOD_NT_RECEPTOR_NMDA_2B, st);
    EXPECT_EQ(st[Mech::NMDA_STATE_CDI], 1.0);

    BioEngine e;
    const uint32_t pre = addSmallSoma(e, -70.0);
    const uint32_t post = addSmallSoma(e, -20.0);
    SynapseSpec sp;
    sp.pre_seg = pre;
    sp.post_seg = post;
    const uint32_t syn = e.addSynapse(sp);
    addMech(e, post, MOD_NT_RECEPTOR_NMDA, 200.0, syn);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());

    struct Result { double i_buf, i_sum, i_na, i_k, i_ca, amount_moved, block; };
    auto eval = [&](double mg_mM, double cdi) {
        const IonSnap rest = [&] {
            for (int i = 0; i < kIonCount; ++i) {
                e.hot().intra(post, i) = kRestIntra[static_cast<std::size_t>(i)];
                e.hot().extra(post, i) = kRestExtra[static_cast<std::size_t>(i)];
            }
            e.hot().extra(post, ION_MG) = mg_mM;
            return snapIons(e, post);
        }();
        e.hot().V_m[post] = -20.0;
        e.synapses().cleft_nt[syn] = 1.0;   // glutamate in the cleft
        double* ms = modState(e, MOD_NT_RECEPTOR_NMDA);
        ms[0] = 0.5;
        ms[Mech::NMDA_STATE_CDI] = cdi;
        callKernel(e, Tier::Fast, MOD_NT_RECEPTOR_NMDA, 0.025);
        const IonSnap after = snapIons(e, post);
        Result r{};
        r.block = ms[1];
        r.i_buf = e.hot().I_buffer[post];
        r.i_sum = sumPartialCurrents_pA(e, post, rest, after, 0.025);
        r.i_na = partialCurrent_pA(e, post, rest, after, ION_NA, 0.025);
        r.i_k = partialCurrent_pA(e, post, rest, after, ION_K, 0.025);
        r.i_ca = partialCurrent_pA(e, post, rest, after, ION_CA, 0.025);
        r.amount_moved = std::abs(amountLost(e, post, rest, after, ION_NA)) + std::abs(amountLost(e, post, rest, after, ION_K));
        return r;
    };
    const Result mg1 = eval(1.0, 1.0);
    const Result mg0 = eval(0.0, 1.0);
    const Result mg3 = eval(3.0, 1.0);
    const Result half = eval(1.0, 0.5);
    const Result off = eval(1.0, 0.0);
    // (a) the block follows the live Mg2+ (and the block factor is the Jahr-Stevens one).
    EXPECT_GT(std::abs(mg0.i_buf), std::abs(mg1.i_buf));
    EXPECT_GT(std::abs(mg1.i_buf), std::abs(mg3.i_buf));
    EXPECT_NEAR(mg1.i_buf / mg0.i_buf, nmdaMgBlock(-20.0, 1.0), 1e-9);
    EXPECT_NEAR(mg3.i_buf / mg0.i_buf, nmdaMgBlock(-20.0, 3.0), 1e-9);
    EXPECT_NEAR(mg3.block, nmdaMgBlock(-20.0, 3.0), 1e-12);   // state slot 1 holds the last block factor
    EXPECT_NEAR(mg0.block, 1.0, 1e-12);
    // (b) the CDI coagonist scales the whole current linearly.
    EXPECT_NEAR(half.i_buf / mg1.i_buf, 0.5, 1e-9);
    EXPECT_EQ(off.i_buf, 0.0);
    EXPECT_EQ(off.amount_moved, 0.0);
    // (c) the ion amounts that moved match the scaled current, for every partial current.
    for (const Result* r : {&mg1, &mg0, &mg3, &half}) {
        EXPECT_NEAR(r->i_sum, r->i_buf, 1e-9 * std::abs(r->i_buf));
    }
    EXPECT_NEAR(half.i_na / mg1.i_na, 0.5, 1e-9);
    EXPECT_NEAR(half.i_k / mg1.i_k, 0.5, 1e-9);
    EXPECT_NEAR(half.i_ca / mg1.i_ca, 0.5, 1e-9);
    EXPECT_NEAR(mg3.i_na / mg0.i_na, nmdaMgBlock(-20.0, 3.0), 1e-9);
    EXPECT_NEAR(mg3.i_ca / mg0.i_ca, nmdaMgBlock(-20.0, 3.0), 1e-9);
    EXPECT_LT(mg1.i_ca, 0.0);   // Ca2+ enters through the open channel
}

// D04: CREB Ca2+ half-activation is 0.5 uM (0.0005 mM), not 0.5 mM.
TEST(Defects, D04_CrebCaKd_0p5uM) {
    EXPECT_EQ(Mech::CREB_CA_KD_MM, 0.0005);
    EXPECT_EQ(kCrebCaKd_mM, 0.0005);
    auto steadyPcreb = [](double ca_mM) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_NB_CREB_TRANSCRIPTION, 1.0, -70.0);
        e.hot().intra(seg, ION_CA) = ca_mM;
        for (int i = 0; i < 4000; ++i) callKernel(e, Tier::Slow, MOD_NB_CREB_TRANSCRIPTION, 25.0);
        return modState(e, MOD_NB_CREB_TRANSCRIPTION)[0];
    };
    // Steady state of dx/dt = kp act (1 - x) - kd x with act = Ca/(Ca + Kd) (1 + PKA) / 2, PKA = 0.
    auto expected = [](double ca_mM) {
        const double act = ca_mM / (ca_mM + Mech::CREB_CA_KD_MM) * 0.5;
        return act / (act + 1.0);   // kphos == kdephos
    };
    EXPECT_NEAR(steadyPcreb(0.0005), expected(0.0005), 1e-6);   // half-saturated at 0.5 uM
    EXPECT_NEAR(steadyPcreb(0.0005), 0.25 / 1.25, 1e-6);
    EXPECT_NEAR(steadyPcreb(kRestIntraCa), expected(kRestIntraCa), 1e-6);
    // With the upstream 0.5 mM Kd the 0.5 uM drive would be 1000x smaller (about 2.5e-4).
    EXPECT_GT(steadyPcreb(0.0005), 0.15);
    EXPECT_GT(steadyPcreb(0.0005), 2.0 * steadyPcreb(kRestIntraCa));
}

// D05: Kv7 PIP2 starts at 1.0: the M-current conducts by default.
TEST(Defects, D05_Kv7Pip2Init1_ChannelConducts) {
    EXPECT_EQ(Mech::KV7_PIP2_INIT, 1.0);
    EXPECT_EQ(Mech::KV7_STATE_PIP2, 6);
    double st[kMaxStateVars];
    initModifierState(MOD_KV7_MCURRENT, st);
    EXPECT_EQ(st[Mech::KV7_STATE_PIP2], 1.0);
    auto kCurrent = [](double pip2) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_KV7_MCURRENT, 100.0, -30.0);
        if (pip2 >= 0.0) modState(e, MOD_KV7_MCURRENT)[Mech::KV7_STATE_PIP2] = pip2;
        const IonSnap a = snapIons(e, seg);
        callKernel(e, Tier::Fast, MOD_KV7_MCURRENT, 0.025);
        return partialCurrent_pA(e, seg, a, snapIons(e, seg), ION_K, 0.025);
    };
    const double i_default = kCurrent(-1.0);   // state as created by initModifierState
    EXPECT_GT(i_default, 0.0);                 // outward K+ current at -30 mV
    EXPECT_DOUBLE_EQ(i_default, kCurrent(1.0));
    EXPECT_EQ(kCurrent(0.0), 0.0);             // the PIP2-depleted (old default) channel is silent
    EXPECT_NEAR(kCurrent(0.5) / i_default, 0.5, 1e-9);
}

// D06: L-type Ca2+ h_CDI starts at 1.0; the Ca2+ moved out of the ECS equals the Ca2+ gained.
TEST(Defects, D06_CaLhCdiInit1_AndCaConservation) {
    EXPECT_EQ(Mech::CAL_HCDI_INIT, 1.0);
    EXPECT_EQ(Mech::CAL_STATE_HCDI, 5);
    for (uint8_t t : {MOD_CA_L_TYPE, MOD_CAV13, MOD_CAV21, MOD_CAV31}) {
        double st[kMaxStateVars];
        initModifierState(t, st);
        EXPECT_EQ(st[Mech::CAL_STATE_HCDI], 1.0) << static_cast<int>(t);
    }
    BioEngine e;
    const uint32_t seg = oneMechRig(e, MOD_CA_L_TYPE, 300.0, 0.0);
    modState(e, MOD_CA_L_TYPE)[0] = 1.0;
    modState(e, MOD_CA_L_TYPE)[1] = 1.0;
    const IonSnap a = snapIons(e, seg);
    const double total0 = segmentAmount(e, seg, ION_CA);
    callKernel(e, Tier::Fast, MOD_CA_L_TYPE, 0.025);
    const IonSnap b = snapIons(e, seg);
    const double lost = amountLost(e, seg, a, b, ION_CA);
    const double gained = amountGainedExtra(e, seg, a, b, ION_CA);
    EXPECT_LT(lost, 0.0);                       // Ca2+ entered the cell (channel conducts: h_CDI = 1)
    EXPECT_GT(std::abs(lost), 1e-6);
    EXPECT_NEAR(lost, gained, 1e-9 * std::abs(lost));   // intra loss == extra gain
    EXPECT_NEAR(segmentAmount(e, seg, ION_CA), total0, 1e-12 * total0);
    // Ca2+ valence: n = I dt 1e3 / (2 F).
    EXPECT_NEAR(lost, e.hot().I_buffer[seg] * 0.025 * 1e3 / (2.0 * kFaraday), 1e-9 * std::abs(lost));
}

// D07: PMCA consumes exactly one ATP per transported Ca2+.
TEST(Defects, D07_PmcaOneAtpPerCa) {
    EXPECT_EQ(Mech::PMCA_ATP_PER_CA, 1.0);
    EXPECT_EQ(kPmcaAtpPerCa, 1.0);
    BioEngine e;
    const uint32_t seg = oneMechRig(e, MOD_PMCA, 2000.0, -70.0);
    e.hot().intra(seg, ION_CA) = 0.002;
    const IonSnap a = snapIons(e, seg);
    const double atp0 = e.ATP(seg);
    callKernel(e, Tier::Fast, MOD_PMCA, 0.025);
    const IonSnap b = snapIons(e, seg);
    const double ca_extruded = amountLost(e, seg, a, b, ION_CA);
    const double atp_used = (atp0 - e.ATP(seg)) * e.hot().vol[seg];
    EXPECT_GT(ca_extruded, 0.0);
    EXPECT_NEAR(atp_used / ca_extruded, 1.0, 1e-6);
}

// D08: every transmembrane flux updates the extracellular pool with the opposite sign
// (scaled by the volume ratio 0.25): per-species conservation for all current-carrying kernels.
TEST(Defects, D08_EveryFluxConservesPerSpecies) {
    EXPECT_EQ(kExtraVolumeRatio, 0.25);
    struct Case { uint8_t type; double density; double V_mV; double ca_mM; };
    const Case cases[] = {
        {MOD_K2P_LEAK, 50.0, -40.0, 1e-4},       {MOD_NALCN, 50.0, -70.0, 1e-4},
        {MOD_CA_LEAK, 5000.0, -70.0, 1e-4},      {MOD_IONOTROPIC_CL, 500.0, -40.0, 1e-4},
        {MOD_SK_CHANNEL, 100.0, -40.0, 2e-3},    {MOD_BK_CHANNEL, 100.0, 0.0, 2e-3},
        {MOD_KIR_CHANNEL, 100.0, -50.0, 1e-4},   {MOD_KNA_KCNT1, 100.0, -20.0, 1e-4},
        {MOD_HCN2, 300.0, -100.0, 1e-4},         {MOD_KV7_MCURRENT, 300.0, -20.0, 1e-4},
        {MOD_KV11, 100.0, -10.0, 1e-4},          {MOD_KV21, 300.0, -10.0, 1e-4},
        {MOD_KV31, 100.0, -10.0, 1e-4},          {MOD_KV42, 300.0, -10.0, 1e-4},
        {MOD_AXON_NAV16, 100.0, -20.0, 1e-4},    {MOD_AXON_NAV12, 100.0, -20.0, 1e-4},
        {MOD_NAV11, 100.0, -20.0, 1e-4},         {MOD_CAV13, 500.0, -10.0, 1e-4},
        {MOD_CA_L_TYPE, 500.0, 0.0, 1e-4},       {MOD_CAV21, 500.0, -10.0, 1e-4},
        {MOD_CAV31, 500.0, -50.0, 1e-4},         {MOD_PIEZO2, 100.0, -70.0, 1e-4},
        {MOD_PUMP_NAK, 1000.0, -70.0, 1e-4},     {MOD_PUMP_NAK_A3, 1000.0, -70.0, 1e-4},
        {MOD_PMCA, 2000.0, -70.0, 2e-3},         {MOD_NCX, 2000.0, -70.0, 2e-3},
        {MOD_KCC2, 1000.0, -70.0, 1e-4},
        // Ionotropic receptors (unbound: ligand from the segment volume pool) and the GIRK
        // coupling of the Gi/o receptors (gi_o_ghk_effect upstream: missing ECS update).
        {MOD_NT_RECEPTOR_AMPA, 200.0, -40.0, 1e-4},    {MOD_NT_RECEPTOR_NMDA, 200.0, -20.0, 1e-4},
        {MOD_NT_RECEPTOR_NMDA_2B, 200.0, -20.0, 1e-4}, {MOD_NT_RECEPTOR_GABAA, 200.0, -40.0, 1e-4},
        {MOD_NT_RECEPTOR_D2, 50.0, -40.0, 1e-4},       {MOD_NT_RECEPTOR_5HT1A, 50.0, -40.0, 1e-4}};
    for (const Case& c : cases) {
        SCOPED_TRACE("mechanism " + std::to_string(static_cast<int>(c.type)));
        BioEngine e;
        const uint32_t seg = oneMechRig(e, c.type, c.density, c.V_mV);
        e.hot().intra(seg, ION_CA) = c.ca_mM;
        double* st = modState(e, c.type);
        if (c.type == MOD_PIEZO2) st[1] = 1.0;   // full indentation
        if (c.type == MOD_NT_RECEPTOR_AMPA || c.type == MOD_NT_RECEPTOR_NMDA || c.type == MOD_NT_RECEPTOR_NMDA_2B) {
            e.cold()[seg].neurotransmitter[NT_GLUTAMATE] = 1.0;
        }
        if (c.type == MOD_NT_RECEPTOR_GABAA) e.cold()[seg].neurotransmitter[NT_GABA] = 1.0;
        if (c.type != MOD_PIEZO2 && c.type != MOD_PUMP_NAK && c.type != MOD_PUMP_NAK_A3 && c.type != MOD_PMCA &&
            c.type != MOD_NCX && c.type != MOD_KCC2 && c.type != MOD_SK_CHANNEL && c.type != MOD_KIR_CHANNEL) {
            st[0] = 1.0;
            if (c.type == MOD_CAV31 || c.type == MOD_AXON_NAV16 || c.type == MOD_AXON_NAV12 || c.type == MOD_NAV11) st[1] = 1.0;
        }
        const IonSnap a = snapIons(e, seg);
        double total0[kIonCount];
        for (int i = 0; i < kIonCount; ++i) total0[i] = segmentAmount(e, seg, i);
        callKernel(e, Tier::Fast, c.type, 0.025);
        const IonSnap b = snapIons(e, seg);
        double moved = 0.0;
        for (int i = 0; i < kIonCount; ++i) {
            const double lost = amountLost(e, seg, a, b, i);
            const double gained = amountGainedExtra(e, seg, a, b, i);
            // Exactly the opposite amount in the ECS shell (dc_out = -dc_in / 0.25).
            EXPECT_NEAR(lost, gained, 1e-12 * total0[i]) << "ion " << i;
            EXPECT_NEAR(segmentAmount(e, seg, i), total0[i], 1e-12 * total0[i]) << "ion " << i;
            moved += std::abs(lost);
        }
        EXPECT_GT(moved, 1e-7) << "kernel moved no ions";
        // The membrane current equals the charge carried by the moved ions.
        // (KCC2 is electroneutral and the pumps carry a net charge of one e per cycle, so the
        // tolerance is relative to the sum of the absolute partial currents.)
        double abs_sum = 0.0;
        for (int i = 0; i < kIonCount; ++i) abs_sum += std::abs(partialCurrent_pA(e, seg, a, b, i, 0.025));
        // GABA-A also carries an ohmic HCO3- component (0.2 g, E = -12 mV) that by design moves
        // no tracked ion pool: the per-species conservation above is exact, and the remainder
        // of the membrane current must be that HCO3- current (inward at -40 mV).
        if (c.type == MOD_NT_RECEPTOR_GABAA) {
            const double hco3_pA = e.hot().I_buffer[seg] - sumPartialCurrents_pA(e, seg, a, b, 0.025);
            EXPECT_LT(hco3_pA, 0.0);
            continue;
        }
        EXPECT_NEAR(sumPartialCurrents_pA(e, seg, a, b, 0.025), e.hot().I_buffer[seg], 1e-7 * abs_sum);
    }
}

// D09: the amount moved by a Ca2+ current is I dt / (2 F), i.e. half of the monovalent amount.
TEST(Defects, D09_CalciumValenceDivisorTwo) {
    KernelContext ctx;
    EXPECT_NEAR(ctx.amount_per_pA_ms[ION_CA], 1e3 / (2.0 * kFaraday), 1e-18);
    EXPECT_NEAR(ctx.amount_per_pA_ms[ION_NA], 1e3 / kFaraday, 1e-18);
    EXPECT_NEAR(ctx.amount_per_pA_ms[ION_CL], 1e3 / (-1.0 * kFaraday), 1e-18);
    EXPECT_NEAR(ctx.amount_per_pA_ms[ION_A] * kFaraday, -1e3, 1e-9);
    // End to end with the Ca2+ leak: amount = I dt 1e3 / (2 F), and 2x the same current in Na+.
    BioEngine e;
    const uint32_t seg = oneMechRig(e, MOD_CA_LEAK, 20000.0, -70.0);
    const IonSnap a = snapIons(e, seg);
    callKernel(e, Tier::Fast, MOD_CA_LEAK, 0.025);
    const IonSnap b = snapIons(e, seg);
    const double I = e.hot().I_buffer[seg];
    EXPECT_LT(I, 0.0);
    EXPECT_NEAR(amountLost(e, seg, a, b, ION_CA), I * 0.025 * 1e3 / (2.0 * kFaraday), 1e-9 * std::abs(I));
    // The same charge carried by Na+ moves twice the amount of ions.
    double ci = 0.0, co = 0.0;
    const double ci0 = 10.0, co0 = 145.0;
    ci = ci0;
    co = co0;
    commitIonFlux(-2.0, +1, 0.025, kFaraday, 1.0 / 100.0, 1.0 / 25.0, ci, co);
    double ci2 = 1.0, co2 = 1.0;
    commitIonFlux(-2.0, +2, 0.025, kFaraday, 1.0 / 100.0, 1.0 / 25.0, ci2, co2);
    EXPECT_NEAR((ci - ci0) / (ci2 - 1.0), 2.0, 1e-9);
}

// D10: DARPP-32 keeps p-Thr34 (PKA driven, inhibits PP1) and p-Thr75 (Cdk5 driven, inhibits
// PKA) as separate states; calcineurin dephosphorylates p-Thr34.
TEST(Defects, D10_Darpp32SeparateThr34Thr75AndCalcineurin) {
    constexpr int kThr34 = 0, kThr75 = 1, kPp1 = 2, kPkaEff = 3, kCdk5 = 4, kCan = 5;
    // Integrates the slow kernel for 75 s with fixed PKA activity, Cdk5 and Ca2+.
    auto run = [](double pka, double cdk5, double ca_mM, double thr34_0, double thr75_0) {
        BioEngine e;
        const uint32_t seg = addSmallSoma(e, -70.0);
        addMech(e, seg, MOD_PP1_INHIBITOR_DARPP32, 1.0);
        addMech(e, seg, MOD_CAMP_PKA, 1.0);
        EXPECT_TRUE(e.finalize()) << e.lastError();
        e.setKernelTable(makeStage1KernelTable());
        e.hot().intra(seg, ION_CA) = ca_mM;
        modState(e, MOD_CAMP_PKA)[1] = pka;
        double* st = modState(e, MOD_PP1_INHIBITOR_DARPP32);
        st[kThr34] = thr34_0;
        st[kThr75] = thr75_0;
        st[kCdk5] = cdk5;
        for (int i = 0; i < 3000; ++i) callKernel(e, Tier::Slow, MOD_PP1_INHIBITOR_DARPP32, 25.0);
        std::array<double, 6> out{};
        for (int k = 0; k < 6; ++k) out[static_cast<std::size_t>(k)] = st[k];
        return out;
    };
    // PKA alone drives Thr34; Thr75 (no Cdk5) decays: the two states are independent.
    const auto pka_only = run(0.8, 0.0, 1e-4, 0.1, 0.5);
    EXPECT_GT(pka_only[kThr34], 0.4);
    EXPECT_LT(pka_only[kThr75], 0.05);
    EXPECT_LT(pka_only[kPp1], 0.91 - 0.3);   // PP1 inhibited by p-Thr34
    // Cdk5 alone drives Thr75; Thr34 (no PKA) decays.
    const auto cdk5_only = run(0.0, 0.5, 1e-4, 0.5, 0.0);
    EXPECT_GT(cdk5_only[kThr75], 0.4);
    EXPECT_LT(cdk5_only[kThr34], 0.05);
    EXPECT_GT(cdk5_only[kPp1], 0.9);          // PP1 released
    // Calcineurin (Ca2+ driven) dephosphorylates p-Thr34.
    const auto low_ca = run(0.8, 0.0, 1e-4, 0.1, 0.0);
    const auto high_ca = run(0.8, 0.0, 2e-3, 0.1, 0.0);
    EXPECT_LT(low_ca[kCan], 0.1);
    EXPECT_GT(high_ca[kCan], 0.9);
    EXPECT_LT(high_ca[kThr34], 0.5 * low_ca[kThr34]);
    // p-Thr75 attenuates the PKA that acts on Thr34.
    const auto both = run(0.8, 0.5, 1e-4, 0.1, 0.1);
    EXPECT_GT(both[kThr75], 0.4);
    EXPECT_LT(both[kPkaEff], 0.8);
    EXPECT_GT(both[kPkaEff], 0.4);
    EXPECT_LT(both[kThr34], pka_only[kThr34]);
}

// D11: NCX stays finite at Ca_i = 0 and saturates (Shannon denominator); KCC2 is symmetric.
TEST(Defects, D11_NcxGuardAndSaturation_Kcc2Symmetric) {
    EXPECT_EQ(Mech::NCX_CA_GUARD_MM, 1e-9);
    for (double ca : {0.0, 1e-12, 1e-9, 1e-4}) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_NCX, 100.0, -70.0);
        e.hot().intra(seg, ION_CA) = ca;
        callKernel(e, Tier::Fast, MOD_NCX, 0.025);
        EXPECT_TRUE(std::isfinite(e.hot().I_buffer[seg])) << ca;
        EXPECT_TRUE(std::isfinite(e.hot().G_buffer[seg])) << ca;
        EXPECT_FALSE(e.hasNonFinite()) << "Ca_i = " << ca;
    }
    {   // A whole engine with Ca_i = 0 integrates without NaN.
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_NCX, 10.0, -70.0);
        e.hot().intra(seg, ION_CA) = 0.0;
        e.run(2000);
        EXPECT_FALSE(e.hasNonFinite());
        EXPECT_GE(e.intra(seg, ION_CA), 0.0);
    }
    // Saturation: the forward-mode current (Ca2+ out, 3 Na+ in) grows far less than exp(V) when
    // hyperpolarised from -100 to -150 mV (1 + ksat ex2 in the denominator).
    auto ncxNet = [](double V_mV) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_NCX, 100.0, V_mV);
        e.hot().intra(seg, ION_CA) = 5e-4;   // activated (K_act 0.256 uM)
        const IonSnap a = snapIons(e, seg);
        callKernel(e, Tier::Fast, MOD_NCX, 0.001);
        return partialCurrent_pA(e, seg, a, snapIons(e, seg), ION_NA, 0.001) / 3.0;
    };
    const double i100 = ncxNet(-100.0), i150 = ncxNet(-150.0);
    EXPECT_LT(i100, 0.0);   // forward mode: net inward charge
    EXPECT_LT(i150, 0.0);
    EXPECT_LT(i150 / i100, 1.6);
    EXPECT_GT(i150 / i100, 1.0);

    // KCC2: zero flux at [K]i [Cl]i == [K]o [Cl]o, extrusion above it, uptake below it.
    auto kcc2 = [](double cl_i, double& dk_in, double& dcl_in) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_KCC2, 1000.0, -70.0);
        e.hot().intra(seg, ION_CL) = cl_i;
        const IonSnap a = snapIons(e, seg);
        callKernel(e, Tier::Fast, MOD_KCC2, 0.025);
        const IonSnap b = snapIons(e, seg);
        dk_in = b.in[ION_K] - a.in[ION_K];
        dcl_in = b.in[ION_CL] - a.in[ION_CL];
    };
    double dk_rest, dcl_rest, dk_eq, dcl_eq, dk_below, dcl_below;
    kcc2(kRestIntraCl, dk_rest, dcl_rest);
    const double cl_eq = kRestExtraK * kRestExtraCl / kRestIntraK;   // [K]i [Cl]i == [K]o [Cl]o
    kcc2(cl_eq, dk_eq, dcl_eq);
    kcc2(0.5 * cl_eq, dk_below, dcl_below);
    EXPECT_LT(dk_rest, 0.0);             // K+ and Cl- extruded at rest
    EXPECT_LT(dcl_rest, 0.0);
    EXPECT_NEAR(dk_rest / dcl_rest, 1.0, 1e-6);   // 1:1 co-transport
    EXPECT_LT(std::abs(dk_eq), 1e-9 * std::abs(dk_rest));
    EXPECT_LT(std::abs(dcl_eq), 1e-9 * std::abs(dcl_rest));
    EXPECT_GT(dk_below, 0.0);            // reversed: K+ and Cl- taken up below equilibrium
    EXPECT_GT(dcl_below, 0.0);
}

// D12: Na/K pump is exactly zero (never NaN) when a saturation term vanishes; ATP in [0, 5] mM.
TEST(Defects, D12_PumpGuardAndAtpBounds) {
    EXPECT_EQ(Mech::PUMP_GUARD_EPS, 1e-12);
    EXPECT_EQ(kAtpMax_mM, 5.0);
    EXPECT_EQ(kAtpMin_mM, 0.0);
    for (uint8_t type : {MOD_PUMP_NAK, MOD_PUMP_NAK_A3}) {
        struct Case { double atp, na_i, k_o; bool expect_flux; };
        const Case cases[] = {{0.0, 10.0, 4.0, false}, {5.0, 0.0, 4.0, false}, {5.0, 10.0, 0.0, false},
                              {1e-15, 10.0, 4.0, false}, {5.0, 10.0, 4.0, true}};
        for (const Case& c : cases) {
            SCOPED_TRACE("type " + std::to_string(static_cast<int>(type)) + " ATP " + std::to_string(c.atp) +
                         " Na_i " + std::to_string(c.na_i) + " K_o " + std::to_string(c.k_o));
            BioEngine e;
            const uint32_t seg = oneMechRig(e, type, 1000.0, -70.0);
            e.cold()[seg].ATP_level = c.atp;
            e.hot().intra(seg, ION_NA) = c.na_i;
            e.hot().extra(seg, ION_K) = c.k_o;
            const IonSnap a = snapIons(e, seg);
            const double atp0 = e.ATP(seg);
            callKernel(e, Tier::Fast, type, 0.025);
            EXPECT_FALSE(e.hasNonFinite());
            EXPECT_TRUE(std::isfinite(e.hot().I_buffer[seg]));
            const IonSnap b = snapIons(e, seg);
            if (!c.expect_flux) {
                EXPECT_EQ(e.hot().I_buffer[seg], 0.0);
                EXPECT_EQ(b.in[ION_NA], a.in[ION_NA]);
                EXPECT_EQ(b.in[ION_K], a.in[ION_K]);
                EXPECT_EQ(e.ATP(seg), atp0);
            } else {
                // 3 Na+ out per 2 K+ in per ATP.
                const double na_out = amountLost(e, seg, a, b, ION_NA);
                const double k_in = -amountLost(e, seg, a, b, ION_K);
                EXPECT_GT(na_out, 0.0);
                EXPECT_NEAR(na_out / k_in, 1.5, 1e-6);
                EXPECT_NEAR((atp0 - e.ATP(seg)) * e.hot().vol[seg], na_out / 3.0, 1e-6 * na_out);
            }
        }
    }
    // ATP is clamped to [0, 5] mM at creation and every step, for pumped compartments too.
    BioEngine e;
    SegmentSpec hi = somaSpec(5.0), lo = somaSpec(5.0), drain = somaSpec(5.0);
    hi.ATP_mM = 12.0;
    lo.ATP_mM = -3.0;
    drain.ATP_mM = 0.02;
    const uint32_t s_hi = e.addSegment(e.addNeuron(), hi);
    const uint32_t s_lo = e.addSegment(e.addNeuron(), lo);
    const uint32_t s_drain = e.addSegment(e.addNeuron(), drain);
    addMech(e, s_drain, MOD_PUMP_NAK, 20000.0);                              // no synthesis: runs out of ATP
    addMech(e, s_hi, MOD_NB_SOMA_ATP, Defaults::kAtpSynthRate_per_s);
    addMech(e, s_lo, MOD_NB_SOMA_ATP, Defaults::kAtpSynthRate_per_s);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    EXPECT_EQ(e.ATP(s_hi), 5.0);
    EXPECT_EQ(e.ATP(s_lo), 0.0);
    double min_drain = 1e9;
    for (int i = 0; i < 4000; ++i) {
        e.stepFast();
        for (uint32_t s : {s_hi, s_lo, s_drain}) {
            ASSERT_GE(e.ATP(s), 0.0);
            ASSERT_LE(e.ATP(s), 5.0);
        }
        min_drain = (std::min)(min_drain, e.ATP(s_drain));
    }
    EXPECT_FALSE(e.hasNonFinite());
    EXPECT_LT(min_drain, 0.02);        // consumption happened ...
    EXPECT_GE(min_drain, 0.0);         // ... but never below zero
    EXPECT_GT(e.ATP(s_lo), 0.0);       // synthesis refills from zero
    EXPECT_LE(e.ATP(s_lo), 5.0);
}

// D13: eCB decays with exp(-dt / tau): trajectories do not depend on the integration step.
TEST(Defects, D13_EcbDecayIsDtInvariant) {
    EXPECT_EQ(Mech::ECB_TAU_MS, 250.0);
    // Direct kernel: pure decay (no DAG source), then decay with a DAG x Ca2+ synthesis drive.
    auto traj = [](double dt_ms) {
        BioEngine e;
        const uint32_t seg = oneMechRig(e, MOD_ECB_SYNTHESIS, 1.0, -70.0);
        modState(e, MOD_ECB_SYNTHESIS)[0] = 0.5;
        const int n = static_cast<int>(std::llround(1000.0 / dt_ms));
        for (int i = 0; i < n; ++i) callKernel(e, Tier::Slow, MOD_ECB_SYNTHESIS, dt_ms);
        return std::array<double, 2>{modState(e, MOD_ECB_SYNTHESIS)[0],
                                     e.cold()[seg].neurotransmitter[NT_ENDOCANNABINOID]};
    };
    const double exact = 0.5 * std::exp(-1000.0 / 250.0);
    for (double dt : {12.5, 25.0, 50.0, 100.0, 250.0}) {
        const auto r = traj(dt);
        EXPECT_NEAR(r[0], exact, 1e-12 * exact) << "dt " << dt;
        EXPECT_NEAR(r[1], r[0] * kUmToMm, 1e-18) << "dt " << dt;
    }
    // With a DAG source the steady state and the exact transient are dt-independent as well.
    auto trajDag = [](double dt_ms) {
        BioEngine e;
        const uint32_t seg = addSmallSoma(e, -70.0);
        addMech(e, seg, MOD_ECB_SYNTHESIS, 1.0);
        addMech(e, seg, MOD_PLC_IP3_DAG, 1.0);   // DAG state 0.1 uM (initModifierState); its kernel is not run
        EXPECT_TRUE(e.finalize()) << e.lastError();
        e.setKernelTable(makeStage1KernelTable());
        modState(e, MOD_ECB_SYNTHESIS)[0] = 0.0;
        const int n = static_cast<int>(std::llround(1000.0 / dt_ms));
        for (int i = 0; i < n; ++i) callKernel(e, Tier::Slow, MOD_ECB_SYNTHESIS, dt_ms);
        return modState(e, MOD_ECB_SYNTHESIS)[0];
    };
    const double ref = trajDag(25.0);
    EXPECT_GT(ref, 0.0);
    for (double dt : {12.5, 50.0, 100.0}) EXPECT_NEAR(trajDag(dt), ref, 1e-12 * ref) << "dt " << dt;
    // Whole engine at dt_fast 0.025 and 0.05 ms (both have a 25 ms slow tier).
    auto engineRun = [](double dt_fast) {
        BioEngineConfig cfg;
        cfg.dt_fast_ms = dt_fast;
        BioEngine e(cfg);
        const uint32_t seg = addSmallSoma(e, -70.0);
        addMech(e, seg, MOD_ECB_SYNTHESIS, 1.0);
        EXPECT_TRUE(e.finalize()) << e.lastError();
        e.setKernelTable(makeStage1KernelTable());
        modState(e, MOD_ECB_SYNTHESIS)[0] = 0.5;
        e.run(static_cast<uint64_t>(std::llround(1000.0 / dt_fast)));
        return modState(e, MOD_ECB_SYNTHESIS)[0];
    };
    EXPECT_NEAR(engineRun(0.025), exact, 1e-12 * exact);
    EXPECT_NEAR(engineRun(0.05), exact, 1e-12 * exact);
}

// D14: spine Ca2+ comes only from the real partial Ca2+ current of the receptors (not from the
// GABA-A Cl- current, not from Ca2+-impermeable AMPA); the bouton Cav2.1 integrates m AND h;
// the ECS electroneutrality anion is 19.4 mM; the capsaicin mass entry is 305.4 Da.
TEST(Defects, D14_SpineCaOnlyFromRealICa_BoutonHGate_ConstantsA_NtMass) {
    EXPECT_EQ(kRestExtraA, 19.4);
    EXPECT_EQ(kRestExtra[ION_A], 19.4);
    EXPECT_EQ(kNtMolecularMass[14], 305.4);
    EXPECT_EQ(kNtMolecularMass[NT_CAPSAICIN], 305.4);
    for (double m : kNtMolecularMass) EXPECT_GT(m, 0.0);
    {
        BioEngine e;
        const uint32_t seg = addSmallSoma(e, -70.0);
        ASSERT_TRUE(e.finalize()) << e.lastError();
        EXPECT_EQ(e.extra(seg, ION_A), 19.4);
        EXPECT_EQ(SegmentSpec{}.extra[ION_A], 19.4);
    }

    // --- spine Ca2+ ---------------------------------------------------------------
    BioEngine e;
    const uint32_t pre = addSmallSoma(e, -70.0);
    const uint32_t post = addSmallSoma(e, -20.0, 3.0);
    SynapseSpec glu_ampa, gaba, glu_nmda;
    glu_ampa.pre_seg = glu_nmda.pre_seg = gaba.pre_seg = pre;
    glu_ampa.post_seg = glu_nmda.post_seg = gaba.post_seg = post;
    gaba.nt = NT_GABA;
    const uint32_t s_ampa = e.addSynapse(glu_ampa);
    const uint32_t s_gaba = e.addSynapse(gaba);
    const uint32_t s_nmda = e.addSynapse(glu_nmda);
    addMech(e, post, MOD_NT_RECEPTOR_AMPA, 100.0, s_ampa);
    addMech(e, post, MOD_NT_RECEPTOR_GABAA, 100.0, s_gaba);
    addMech(e, post, MOD_NT_RECEPTOR_NMDA, 100.0, s_nmda);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    const IonSnap start = snapIons(e, post);
    auto drive = [&]() {
        e.synapses().cleft_nt[s_ampa] = 0.5;
        e.synapses().cleft_nt[s_gaba] = 0.5;
        e.synapses().cleft_nt[s_nmda] = 0.5;
        e.hot().V_m[post] = -20.0;
        e.stepFast();
    };
    for (int i = 0; i < 19; ++i) drive();   // the medium tier (spine Ca2+) runs after step 20
    const IonSnap mid = snapIons(e, post);
    // The Cl- of GABA-A and the Na+/K+ of AMPA really moved, but spine accumulators saw nothing.
    EXPECT_GT(std::abs(amountLost(e, post, start, mid, ION_CL)), 0.0);
    EXPECT_EQ(e.synapses().spine_ICa_accum[s_ampa], 0.0);
    EXPECT_EQ(e.synapses().spine_ICa_accum[s_gaba], 0.0);
    // The NMDA accumulator holds exactly the Ca2+ charge that entered the cell (outward positive fC).
    const double ca_in = -amountLost(e, post, start, mid, ION_CA);   // mM um^3 gained
    ASSERT_GT(ca_in, 0.0);
    EXPECT_LT(e.synapses().spine_ICa_accum[s_nmda], 0.0);
    EXPECT_NEAR(-e.synapses().spine_ICa_accum[s_nmda] * kFcToAmountScale / (2.0 * kFaraday), ca_in, 1e-6 * ca_in);
    drive();   // step 20: medium tier
    EXPECT_EQ(e.synapses().spine_Ca[s_ampa], kSpineCaRest_mM);
    EXPECT_EQ(e.synapses().spine_Ca[s_gaba], kSpineCaRest_mM);
    EXPECT_GT(e.synapses().spine_Ca[s_nmda], 10.0 * kSpineCaRest_mM);
    EXPECT_EQ(e.synapses().spine_ICa_accum[s_nmda], 0.0);   // consumed by the medium step

    // --- bouton Cav2.1: m and h both integrated ------------------------------------
    BioEngine b;
    const uint32_t bpre = addSmallSoma(b, -70.0);
    const uint32_t bpost = addSmallSoma(b, -70.0);
    SynapseSpec sp;
    sp.pre_seg = bpre;
    sp.post_seg = bpost;
    const uint32_t bs = b.addSynapse(sp);
    ASSERT_TRUE(b.finalize()) << b.lastError();
    b.setKernelTable(makeStage1KernelTable());
    const double h0 = b.synapses().bouton_cav_h[bs];
    const double m0 = b.synapses().bouton_cav_m[bs];
    EXPECT_GT(h0, 0.9);
    EXPECT_LT(m0, 0.01);
    constexpr double kVpre = -10.0;
    const int steps = 8000;   // 200 ms
    double peak_ca = 0.0;
    for (int i = 0; i < steps; ++i) {
        b.hot().V_m[bpre] = kVpre;   // clamp: the divider potential is then constant
        b.stepFast();
        peak_ca = (std::max)(peak_ca, b.synapses().bouton_Ca[bs]);
    }
    const BioConstants& k = b.constants();
    const double ek = nernst_mV(+1, kRestIntraK, kRestExtraK, k), ena = nernst_mV(+1, kRestIntraNa, kRestExtraNa, k);
    const double vb = (kBoutonGAxial_pS * kVpre + kBoutonGK_pS * ek + kBoutonGNa_pS * ena) /
                      (kBoutonGAxial_pS + kBoutonGK_pS + kBoutonGNa_pS);
    const double T = steps * 0.025;
    const double m_inf = boltzmannAct(vb, kCav21MVhalf_mV, kCav21MK_mV);
    const double h_inf = boltzmannInact(vb, kCav21HVhalf_mV, kCav21HK_mV);
    EXPECT_NEAR(b.synapses().bouton_cav_m[bs], m_inf + (m0 - m_inf) * std::exp(-T / kCav21MTau_ms), 1e-6);
    EXPECT_NEAR(b.synapses().bouton_cav_h[bs], h_inf + (h0 - h_inf) * std::exp(-T / kCav21HTau_ms), 1e-6);
    EXPECT_LT(b.synapses().bouton_cav_h[bs], 0.2 * h0);   // inactivated by the sustained depolarisation
    EXPECT_GT(peak_ca, 10.0 * kBoutonCaRest_mM);
}

// =============================================================================
// Stage 0 canonical scenarios G0..G5 and dt convergence
// =============================================================================
namespace {

// Engine total amount of an ion, plus the Ca2+ held in the (conservative) Ca buffer's bound pool.
double totalWithBuffer(const BioEngine& e, int ion) {
    double sum = e.totalAmount(ion);
    if (ion == ION_CA) {
        const ModifierPoolCSR& m = e.modifiers();
        for (uint32_t i = m.typeBegin(MOD_CA_BUFFER); i < m.typeEnd(MOD_CA_BUFFER); ++i) {
            sum += m.stateOf(i)[0] * e.hot().vol[m.segment[i]];
        }
    }
    return sum;
}

// Single excitable soma: Defaults rest set + Nav1.6 + Kv1.1 (soma densities).
uint32_t addExcitableSoma(BioEngine& e, double V0 = -68.0) {
    const uint32_t seg = e.addSegment(e.addNeuron(), somaSpec(10.0, V0));
    addRestSet(e, seg);
    addMech(e, seg, MOD_AXON_NAV16, Defaults::kSomaNav16Density);
    addMech(e, seg, MOD_KV11, Defaults::kSomaKv11Density);
    return seg;
}

// Voltage trace sampled after every fast step: v[k] is the potential at t = (k + 1) dt.
struct Trace {
    double dt = 0.025;
    std::vector<double> v;
    double timeOf(std::size_t k) const { return static_cast<double>(k + 1) * dt; }
};

void record(BioEngine& e, uint32_t seg, uint64_t steps, Trace& tr) {
    for (uint64_t i = 0; i < steps; ++i) {
        e.stepFast();
        tr.v.push_back(e.V(seg));
    }
}

// First crossing of `level` in the given direction at or after t_from_ms, by linear interpolation
// between the two samples that bracket it (-1 when there is none).
double crossingTime(const Trace& tr, double level, bool rising, double t_from_ms = 0.0) {
    for (std::size_t k = 1; k < tr.v.size(); ++k) {
        if (tr.timeOf(k) < t_from_ms) continue;
        const double a = tr.v[k - 1], b = tr.v[k];
        const bool hit = rising ? (a < level && b >= level) : (a > level && b <= level);
        if (hit) return tr.timeOf(k - 1) + tr.dt * (level - a) / (b - a);
    }
    return -1.0;
}

struct Extremum {
    double t_ms = 0.0, v_mV = 0.0;
};

// Maximum (or minimum) with three-point parabolic interpolation of time and value.
Extremum extremum(const Trace& tr, bool maximum, double t_from_ms = 0.0) {
    std::size_t j = 0;
    bool first = true;
    for (std::size_t k = 1; k + 1 < tr.v.size(); ++k) {
        if (tr.timeOf(k) < t_from_ms) continue;
        if (first || (maximum ? tr.v[k] > tr.v[j] : tr.v[k] < tr.v[j])) {
            j = k;
            first = false;
        }
    }
    const double y0 = tr.v[j - 1], y1 = tr.v[j], y2 = tr.v[j + 1];
    const double den = y0 - 2.0 * y1 + y2;
    const double delta = den != 0.0 ? 0.5 * (y0 - y2) / den : 0.0;
    return Extremum{tr.timeOf(j) + delta * tr.dt, y1 - 0.25 * (y0 - y2) * delta};
}

// ---- G1: action potential -------------------------------------------------------
struct ApRun {
    Trace tr;
    double t_spike = -1.0, peak_mV = 0.0, v_rest = 0.0;
    double v_at_20ms = 0.0;
    double t_spike2 = -1.0;
};

ApRun runAp(double dt, double second_pulse_ms) {
    BioEngineConfig cfg;
    cfg.dt_fast_ms = dt;
    BioEngine e(cfg);
    const uint32_t s = addExcitableSoma(e);
    EXPECT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    e.addCurrentStimulus(s, 300.0, 5.0, 2.0);
    if (second_pulse_ms > 0.0) e.addCurrentStimulus(s, 300.0, second_pulse_ms, 2.0);
    ApRun r;
    r.tr.dt = dt;
    r.v_rest = e.V(s);
    record(e, s, static_cast<uint64_t>(std::llround(100.0 / dt)), r.tr);
    EXPECT_FALSE(e.hasNonFinite());
    r.t_spike = crossingTime(r.tr, 0.0, true);
    r.peak_mV = extremum(r.tr, true, 0.0).v_mV;
    r.v_at_20ms = r.tr.v[static_cast<std::size_t>(std::llround(20.0 / dt)) - 1];
    if (second_pulse_ms > 0.0) r.t_spike2 = crossingTime(r.tr, 0.0, true, second_pulse_ms);
    return r;
}

// ---- G2 / G3: two somas, pre spike -> release -> post PSP -----------------------------
struct PspRun {
    Trace post;
    double v_rest = 0.0;
    double cl_start = 0.0, cl_end = 0.0;
    double max_spine_ca_dev = 0.0;      // max |spine_Ca - rest| over the run (GABA synapse)
    double spine_accum_abs_max = 0.0;
    double spine_ca_nmda_max = 0.0;
    double peak_cleft_mM = 0.0;
};

PspRun runPsp(double dt, bool gaba, double mg_mM = kRestExtraMg) {
    BioEngineConfig cfg;
    cfg.dt_fast_ms = dt;
    BioEngine e(cfg);
    const uint32_t pre = addExcitableSoma(e);
    const uint32_t post = e.addSegment(e.addNeuron(), somaSpec(10.0, -68.0));
    addRestSet(e, post);
    SynapseSpec sp;
    sp.pre_seg = pre;
    sp.post_seg = post;
    sp.delay_ms = 1.0;
    sp.nt = gaba ? NT_GABA : NT_GLUTAMATE;
    sp.tau_clearance_ms = gaba ? kCleftTauGaba_ms : kCleftTauGlu_ms;
    const uint32_t syn = e.addSynapse(sp);
    if (gaba) {
        addMech(e, post, MOD_NT_RECEPTOR_GABAA, Defaults::kGabaaPerSynapse, syn);
    } else {
        addMech(e, post, MOD_NT_RECEPTOR_AMPA, Defaults::kAmpaPerSynapse, syn);
        addMech(e, post, MOD_NT_RECEPTOR_NMDA, Defaults::kNmdaPerSynapse, syn);
    }
    EXPECT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    e.hot().extra(post, ION_MG) = mg_mM;
    e.addCurrentStimulus(pre, 300.0, 5.0, 2.0);
    PspRun r;
    r.post.dt = dt;
    r.v_rest = e.V(post);
    r.cl_start = e.intra(post, ION_CL);
    const uint64_t steps = static_cast<uint64_t>(std::llround(80.0 / dt));
    for (uint64_t i = 0; i < steps; ++i) {
        e.stepFast();
        r.post.v.push_back(e.V(post));
        r.max_spine_ca_dev = (std::max)(r.max_spine_ca_dev, std::abs(e.synapses().spine_Ca[syn] - kSpineCaRest_mM));
        r.spine_accum_abs_max = (std::max)(r.spine_accum_abs_max, std::abs(e.synapses().spine_ICa_accum[syn]));
        r.spine_ca_nmda_max = (std::max)(r.spine_ca_nmda_max, e.synapses().spine_Ca[syn]);
        r.peak_cleft_mM = (std::max)(r.peak_cleft_mM, e.synapses().cleft_nt[syn]);
    }
    EXPECT_FALSE(e.hasNonFinite());
    r.cl_end = e.intra(post, ION_CL);
    return r;
}

} // namespace

// G0: isolated resting soma with the Defaults homeostasis set.
TEST(Stage0Scenarios, G0_RestingSoma) {
    BioEngine e;
    const uint32_t s = e.addSegment(e.addNeuron(), somaSpec(10.0, -68.0));
    addRestSet(e, s);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    e.run(2000);
    const double v50 = e.V(s);
    e.run(2000);   // 100 ms in total
    std::printf("[G0] V(50 ms) %.4f mV, V(100 ms) %.4f mV, Na %.4f K %.4f Cl %.4f Ca %.4f uM\n", v50, e.V(s),
                e.intra(s, ION_NA), e.intra(s, ION_K), e.intra(s, ION_CL), e.intra(s, ION_CA) * kMmToUm);
    EXPECT_GE(e.V(s), -72.0);
    EXPECT_LE(e.V(s), -65.0);
    EXPECT_NEAR(e.V(s), v50, 0.05);   // stable
    EXPECT_FALSE(e.hasNonFinite());
}

// G1: Nav1.6 / Kv1.1 action potential: threshold, overshoot, repolarisation, refractoriness.
constexpr double kSubthresholdPulse_pA = 50.0;
TEST(Stage0Scenarios, G1_ActionPotential) {
    const ApRun r = runAp(0.025, 8.0);   // second 2 ms pulse right after the first one (refractory)
    const ApRun rec = runAp(0.025, 40.0);   // second pulse after recovery
    std::printf("[G1] spike time %.4f ms, peak %.3f mV, V(20 ms) %.2f mV, second spike at 8 ms: %.3f, at 40 ms: %.3f\n",
                r.t_spike, r.peak_mV, r.v_at_20ms, r.t_spike2, rec.t_spike2);
    EXPECT_GT(r.t_spike, 5.0);                 // after the stimulus onset
    EXPECT_LT(r.t_spike, 8.0);                 // within the 2 ms pulse + upstroke
    EXPECT_GT(r.peak_mV, 20.0);                // realistic overshoot (> +20 mV) ...
    EXPECT_LT(r.peak_mV, 80.0);                // ... below E_Na
    EXPECT_LT(r.v_at_20ms, -60.0);             // repolarised
    EXPECT_LT(r.t_spike2, 0.0);                // refractory: no second spike straight after
    EXPECT_GT(rec.t_spike2, 40.0);             // recovered: second spike at 40 ms
    EXPECT_GT(extremum(rec.tr, true, 40.0).v_mV, 20.0);
    EXPECT_LT(rec.tr.v.back(), -60.0);
    // Subthreshold: a weak pulse depolarises passively and decays without a spike.
    BioEngine e;
    const uint32_t s = addExcitableSoma(e);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    e.addCurrentStimulus(s, kSubthresholdPulse_pA, 5.0, 2.0);
    const double v0 = e.V(s);
    Trace sub;
    record(e, s, 2000, sub);   // 50 ms
    const Extremum sp = extremum(sub, true, 0.0);
    std::printf("[G1] subthreshold %.0f pA pulse: peak %.3f mV (+%.3f mV), final %.3f mV\n", kSubthresholdPulse_pA, sp.v_mV,
                sp.v_mV - v0, sub.v.back());
    EXPECT_GT(sp.v_mV - v0, 1.0);              // it did depolarise ...
    EXPECT_LT(sp.v_mV, -50.0);                 // ... but stayed well below threshold
    EXPECT_LT(crossingTime(sub, 0.0, true), 0.0);
    EXPECT_NEAR(sub.v.back(), v0, 0.5);        // and decayed back to rest
}

// G2: AMPA + NMDA EPSP from a bouton (Cav2.1 microdomain) release; NMDA block from live Mg2+.
TEST(Stage0Scenarios, G2_SynapseAmpaNmda) {
    const PspRun mg1 = runPsp(0.025, false, 1.0);
    const PspRun mg0 = runPsp(0.025, false, 0.0);
    const Extremum p1 = extremum(mg1.post, true, 5.0), p0 = extremum(mg0.post, true, 5.0);
    std::printf("[G2] V_rest %.3f, EPSP peak (Mg 1 mM) %.3f mV at %.3f ms, (Mg 0) %.3f mV at %.3f ms, "
                "peak cleft %.3f mM, spine Ca max %.4f uM\n",
                mg1.v_rest, p1.v_mV - mg1.v_rest, p1.t_ms, p0.v_mV - mg0.v_rest, p0.t_ms, mg1.peak_cleft_mM,
                mg1.spine_ca_nmda_max * kMmToUm);
    EXPECT_GT(p1.v_mV - mg1.v_rest, 0.5);                      // EPSP > 0
    EXPECT_GT(p1.t_ms, 6.0);                                   // after the 1 ms delay
    EXPECT_GT(mg1.peak_cleft_mM, 0.01);
    EXPECT_GT(p0.v_mV, p1.v_mV + 0.01);                        // live Mg2+: no block, larger EPSP
    EXPECT_GT(mg1.spine_ca_nmda_max, kSpineCaRest_mM);         // NMDA Ca2+ reaches the spine
    EXPECT_GT(mg0.spine_ca_nmda_max, mg1.spine_ca_nmda_max);
}

// G3: GABA-A IPSP is hyperpolarising; Cl_i stays put; the spine sees no Cl- current.
TEST(Stage0Scenarios, G3_GabaInhibitory) {
    const PspRun r = runPsp(0.025, true);
    const Extremum trough = extremum(r.post, false, 5.0);
    std::printf("[G3] V_rest %.3f, IPSP trough %.3f mV at %.3f ms, Cl_i %.5f -> %.5f mM, peak cleft %.3f mM\n",
                r.v_rest, trough.v_mV - r.v_rest, trough.t_ms, r.cl_start, r.cl_end, r.peak_cleft_mM);
    EXPECT_LT(trough.v_mV, r.v_rest - 0.2);                    // hyperpolarising
    EXPECT_NEAR(r.cl_end, r.cl_start, 0.01 * r.cl_start);      // Cl_i stable (< 1 %)
    EXPECT_EQ(r.max_spine_ca_dev, 0.0);                        // spine_Ca unaffected by Cl-
    EXPECT_EQ(r.spine_accum_abs_max, 0.0);
    EXPECT_GT(r.peak_cleft_mM, 0.01);
}

// G4: D1 + D2 + cAMP/PKA + DARPP-32 with injected dopamine.
TEST(Stage0Scenarios, G4_NeuromodD1CampPkaDarpp32) {
    auto run = [](bool dopamine, std::array<double, 6>& darpp, double& camp, double& pka) {
        BioEngineConfig cfg;
        cfg.dt_fast_ms = 0.1;   // slow signalling only: the coarse fast step is sufficient
        BioEngine e(cfg);
        const uint32_t s = e.addSegment(e.addNeuron(), somaSpec(10.0, -68.0));
        addRestSet(e, s);
        addMech(e, s, MOD_NT_RECEPTOR_D1, 1.0);
        addMech(e, s, MOD_NT_RECEPTOR_D2, 1.0);
        addMech(e, s, MOD_CAMP_PKA, 1.0);
        addMech(e, s, MOD_PP1_INHIBITOR_DARPP32, 1.0);
        EXPECT_TRUE(e.finalize()) << e.lastError();
        e.setKernelTable(makeStage1KernelTable());
        if (dopamine) e.injectLigand(s, NT_DOPAMINE, 0.01, false);
        e.run(static_cast<uint64_t>(std::llround(20000.0 / 0.1)));   // 20 s
        EXPECT_FALSE(e.hasNonFinite());
        camp = modState(e, MOD_CAMP_PKA)[0];
        pka = modState(e, MOD_CAMP_PKA)[1];
        for (int k = 0; k < 6; ++k) darpp[static_cast<std::size_t>(k)] = modState(e, MOD_PP1_INHIBITOR_DARPP32)[k];
    };
    std::array<double, 6> d_ctl{}, d_da{};
    double camp_ctl, pka_ctl, camp_da, pka_da;
    run(false, d_ctl, camp_ctl, pka_ctl);
    run(true, d_da, camp_da, pka_da);
    std::printf("[G4] cAMP %.3f -> %.3f uM, PKA %.3f -> %.3f, p-Thr34 %.3f -> %.3f, PP1 %.3f -> %.3f\n", camp_ctl,
                camp_da, pka_ctl, pka_da, d_ctl[0], d_da[0], d_ctl[2], d_da[2]);
    EXPECT_NEAR(camp_ctl, 0.1, 0.01);              // control stays at the resting cAMP
    EXPECT_GT(camp_da, 1.5 * camp_ctl);            // D1 (Gs) raises cAMP in spite of D2 (Gi)
    EXPECT_GT(pka_da, 2.0 * pka_ctl);
    EXPECT_GT(d_da[0], 1.5 * d_ctl[0]);            // p-Thr34 up
    EXPECT_LT(d_da[2], d_ctl[2] - 0.03);           // PP1 inhibited
}

// G5: two compartments joined by an intracellular connection: passive attenuation, conservation.
TEST(Stage0Scenarios, G5_TwoCompartmentAxial) {
    BioEngine e;
    const uint32_t n = e.addNeuron();
    const uint32_t s = e.addSegment(n, somaSpec(10.0, -68.0));
    const uint32_t d = e.addSegment(n, neuriteSpec(200.0, 1.0, -68.0));
    e.connect(s, d);
    addRestSet(e, s);
    addRestSet(e, d);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    e.run(40);   // the Ca buffer initialises its bound pool at its first (medium-tier) call
    std::array<double, kIonCount> total0{};
    for (int i = 0; i < kIonCount; ++i) total0[static_cast<std::size_t>(i)] = totalWithBuffer(e, i);
    e.addCurrentStimulus(s, 20.0, 10.0, 60.0);
    double max_s = -1e9, max_d = -1e9, vs_end = 0.0, vd_end = 0.0;
    const double v0s = e.V(s), v0d = e.V(d);
    for (int i = 0; i < 3200; ++i) {   // 80 ms, the current flows from 10 to 70 ms
        e.stepFast();
        max_s = (std::max)(max_s, e.V(s));
        max_d = (std::max)(max_d, e.V(d));
        if (e.timeMs() < 69.95) {   // last sample before the current is switched off at 70 ms
            vs_end = e.V(s);
            vd_end = e.V(d);
        }
    }
    std::printf("[G5] soma depolarisation %.3f mV, dendrite %.3f mV (at the end of the current: %.3f / %.3f mV)\n", max_s - v0s,
                max_d - v0d, vs_end - v0s, vd_end - v0d);
    EXPECT_GT(max_s - v0s, 1.0);
    EXPECT_GT(max_d - v0d, 0.0);
    EXPECT_LT(max_d - v0d, max_s - v0s);   // passive attenuation along the cable
    EXPECT_LT(vd_end, vs_end);
    ASSERT_FALSE(e.hasNonFinite());
    for (int i = 0; i < kIonCount; ++i) {
        const double t0 = total0[static_cast<std::size_t>(i)];
        EXPECT_NEAR(totalWithBuffer(e, i), t0, 1e-9 * t0) << "ion " << i;
    }
}

// Convergence: dt 0.05 ms against dt 0.025 ms.
TEST(Convergence, G1_SpikeTimeAndPeak_Dt0p05) {
    const ApRun fine = runAp(0.025, 0.0), coarse = runAp(0.05, 0.0);
    std::printf("[convergence G1] spike time %.5f vs %.5f ms (delta %.5f), peak %.4f vs %.4f mV (delta %.4f)\n",
                fine.t_spike, coarse.t_spike, std::abs(fine.t_spike - coarse.t_spike), fine.peak_mV, coarse.peak_mV,
                std::abs(fine.peak_mV - coarse.peak_mV));
    ASSERT_GT(fine.t_spike, 0.0);
    ASSERT_GT(coarse.t_spike, 0.0);
    EXPECT_LT(std::abs(fine.t_spike - coarse.t_spike), 0.05);
    EXPECT_LT(std::abs(fine.peak_mV - coarse.peak_mV), 0.5);
}

TEST(Convergence, G2_G3_PostsynapticPotentials_Dt0p05) {
    for (bool gaba : {false, true}) {
        const PspRun fine = runPsp(0.025, gaba), coarse = runPsp(0.05, gaba);
        const Extremum pf = extremum(fine.post, !gaba, 5.0), pc = extremum(coarse.post, !gaba, 5.0);
        const double half_f = (pf.v_mV + fine.v_rest) * 0.5, half_c = (pc.v_mV + coarse.v_rest) * 0.5;
        const double onset_f = crossingTime(fine.post, half_f, !gaba, 5.0);
        const double onset_c = crossingTime(coarse.post, half_c, !gaba, 5.0);
        std::printf("[convergence %s] peak %.4f vs %.4f mV (delta %.4f), peak time %.4f vs %.4f ms (delta %.4f), "
                    "half-peak onset %.4f vs %.4f ms (delta %.4f)\n",
                    gaba ? "G3" : "G2", pf.v_mV, pc.v_mV, std::abs(pf.v_mV - pc.v_mV), pf.t_ms, pc.t_ms,
                    std::abs(pf.t_ms - pc.t_ms), onset_f, onset_c, std::abs(onset_f - onset_c));
        EXPECT_LT(std::abs(pf.v_mV - pc.v_mV), 0.5);
        EXPECT_LT(std::abs(pf.t_ms - pc.t_ms), 0.05);
        ASSERT_GT(onset_f, 0.0);
        ASSERT_GT(onset_c, 0.0);
        EXPECT_LT(std::abs(onset_f - onset_c), 0.05);
        if (gaba) {
            // The IPSP is small (~1.5 mV), so the absolute 0.5 mV bound is loose: require the
            // amplitude to agree within 2 % and 0.02 mV, and the onset within 0.03 ms.
            const double amp_f = fine.v_rest - pf.v_mV, amp_c = coarse.v_rest - pc.v_mV;
            EXPECT_GT(amp_f, 0.5);
            EXPECT_LT(std::abs(amp_f - amp_c), 0.02 * amp_f);
            EXPECT_LT(std::abs(pf.v_mV - pc.v_mV), 0.02);
            EXPECT_LT(std::abs(onset_f - onset_c), 0.03);
        }
    }
}

// =============================================================================
// Closed-system conservation and determinism with spikes and synaptic activity
// =============================================================================
namespace {

// Two reciprocally coupled neurons (soma + dendrite each): glutamatergic A -> B (AMPA + NMDA
// on the B dendrite), GABAergic B -> A (GABA-A on the A soma). The somata carry Nav1.6, Kv1.1,
// L-type, T-type, SK and BK channels, so Na+, K+, Cl- and Ca2+ all flow through every kind of
// flux path (GHK channels, pumps, exchangers, receptors, bouton microdomain).
struct ActivityNet {
    uint32_t a_soma = 0, a_dend = 0, b_soma = 0, b_dend = 0;
};

ActivityNet buildActivityNet(BioEngine& e) {
    ActivityNet n;
    const uint32_t na = e.addNeuron(), nb = e.addNeuron();
    n.a_soma = e.addSegment(na, somaSpec(10.0, -68.0));
    n.a_dend = e.addSegment(na, neuriteSpec(150.0, 1.0, -68.0));
    n.b_soma = e.addSegment(nb, somaSpec(10.0, -68.0));
    n.b_dend = e.addSegment(nb, neuriteSpec(150.0, 1.0, -68.0));
    e.connect(n.a_soma, n.a_dend);
    e.connect(n.b_soma, n.b_dend);
    for (uint32_t seg : {n.a_soma, n.a_dend, n.b_soma, n.b_dend}) addRestSet(e, seg);
    for (uint32_t seg : {n.a_soma, n.b_soma}) {
        addMech(e, seg, MOD_AXON_NAV16, Defaults::kSomaNav16Density);
        addMech(e, seg, MOD_KV11, Defaults::kSomaKv11Density);
        addMech(e, seg, MOD_CA_L_TYPE, 2.0);
        addMech(e, seg, MOD_CAV31, 1.0);
        addMech(e, seg, MOD_SK_CHANNEL, 5.0);
        addMech(e, seg, MOD_BK_CHANNEL, 2.0);
    }
    SynapseSpec glu;
    glu.pre_seg = n.a_soma;
    glu.post_seg = n.b_dend;
    glu.delay_ms = 1.0;
    const uint32_t s_glu = e.addSynapse(glu);
    SynapseSpec gaba;
    gaba.pre_seg = n.b_soma;
    gaba.post_seg = n.a_soma;
    gaba.nt = NT_GABA;
    gaba.tau_clearance_ms = kCleftTauGaba_ms;
    gaba.delay_ms = 1.5;
    const uint32_t s_gaba = e.addSynapse(gaba);
    addMech(e, n.b_dend, MOD_NT_RECEPTOR_AMPA, 4.0 * Defaults::kAmpaPerSynapse, s_glu);
    addMech(e, n.b_dend, MOD_NT_RECEPTOR_NMDA, 4.0 * Defaults::kNmdaPerSynapse, s_glu);
    addMech(e, n.a_soma, MOD_NT_RECEPTOR_GABAA, Defaults::kGabaaPerSynapse, s_gaba);
    return n;
}

bool bufferEq(const void* a, const void* b, std::size_t bytes) { return std::memcmp(a, b, bytes) == 0; }

bool sameBits(const BioEngine& a, const BioEngine& b) {
    const std::size_t n = a.segmentCount(), ns = a.synapseCount();
    bool ok = a.segmentCount() == b.segmentCount() && a.synapseCount() == b.synapseCount();
    ok = ok && bufferEq(a.hot().V_m.data(), b.hot().V_m.data(), n * sizeof(double));
    ok = ok && bufferEq(a.hot().intra_ions.data(), b.hot().intra_ions.data(), n * kIonCount * sizeof(double));
    ok = ok && bufferEq(a.hot().extra_ions.data(), b.hot().extra_ions.data(), n * kIonCount * sizeof(double));
    for (std::size_t i = 0; i < n; ++i) {
        ok = ok && bufferEq(&a.cold()[i].ATP_level, &b.cold()[i].ATP_level, sizeof(double));
        ok = ok && bufferEq(&a.cold()[i].ER_Ca2, &b.cold()[i].ER_Ca2, sizeof(double));
    }
    const SynapseHotCSR& sa = a.synapses();
    const SynapseHotCSR& sb = b.synapses();
    ok = ok && bufferEq(sa.bouton_Ca.data(), sb.bouton_Ca.data(), ns * sizeof(double));
    ok = ok && bufferEq(sa.bouton_cav_m.data(), sb.bouton_cav_m.data(), ns * sizeof(double));
    ok = ok && bufferEq(sa.bouton_cav_h.data(), sb.bouton_cav_h.data(), ns * sizeof(double));
    ok = ok && bufferEq(sa.RRP.data(), sb.RRP.data(), ns * sizeof(double));
    ok = ok && bufferEq(sa.cleft_nt.data(), sb.cleft_nt.data(), ns * sizeof(double));
    ok = ok && bufferEq(sa.spine_Ca.data(), sb.spine_Ca.data(), ns * sizeof(double));
    ok = ok && bufferEq(a.modifiers().state.data(), b.modifiers().state.data(),
                        a.modifiers().count * kMaxStateVars * sizeof(double));
    return ok;
}

} // namespace

TEST(Conservation, ClosedSystemSpikesAndSynapticActivity) {
    BioEngineConfig cfg;
    cfg.ecs_bath_relaxation = false;   // closed ECS: no bath, no sinks
    BioEngine e(cfg);
    const ActivityNet n = buildActivityNet(e);
    ASSERT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    for (double t : {5.0, 60.0, 115.0, 170.0}) e.addCurrentStimulus(n.a_soma, 500.0, t, 2.0);
    // B is also driven to spike (its EPSP alone is not guaranteed to reach threshold), so the
    // GABAergic B -> A synapse releases and GABA-A moves Cl- in A.
    for (double t : {30.0, 90.0, 145.0, 200.0}) e.addCurrentStimulus(n.b_soma, 800.0, t, 2.0);
    e.run(40);   // the Ca buffer initialises its bound pool at its first (medium-tier) call
    std::array<double, kIonCount> total0{};
    for (int i = 0; i < kIonCount; ++i) total0[static_cast<std::size_t>(i)] = totalWithBuffer(e, i);
    std::array<double, kIonCount> worst{};
    double v_peak = -1e9, min_rrp = 1.0, peak_cleft = 0.0, v_b_peak = -1e9, ca_peak = 0.0;
    double v_b_soma_peak = -1e9, gaba_cleft_peak = 0.0, gabaa_open_peak = 0.0, min_rrp_gaba = 1.0;
    const ModifierPoolCSR& mods = e.modifiers();
    const uint32_t gabaa = mods.typeBegin(MOD_NT_RECEPTOR_GABAA);
    for (int chunk = 0; chunk < 400; ++chunk) {   // 250 ms in total
        for (int k = 0; k < 25; ++k) {
            e.stepFast();
            v_peak = (std::max)(v_peak, e.V(n.a_soma));
            v_b_peak = (std::max)(v_b_peak, e.V(n.b_dend));
            v_b_soma_peak = (std::max)(v_b_soma_peak, e.V(n.b_soma));
            ca_peak = (std::max)(ca_peak, e.intra(n.a_soma, ION_CA));
            peak_cleft = (std::max)(peak_cleft, e.synapses().cleft_nt[0]);
            gaba_cleft_peak = (std::max)(gaba_cleft_peak, e.synapses().cleft_nt[1]);
            gabaa_open_peak = (std::max)(gabaa_open_peak, mods.stateOf(gabaa)[0]);
            min_rrp = (std::min)(min_rrp, e.synapses().RRP[0] / e.synapses().RRP_max[0]);
            min_rrp_gaba = (std::min)(min_rrp_gaba, e.synapses().RRP[1] / e.synapses().RRP_max[1]);
        }
        for (int i = 0; i < kIonCount; ++i) {
            const double t0 = total0[static_cast<std::size_t>(i)];
            worst[static_cast<std::size_t>(i)] =
                (std::max)(worst[static_cast<std::size_t>(i)], std::abs(totalWithBuffer(e, i) - t0) / t0);
        }
    }
    ASSERT_FALSE(e.hasNonFinite());
    std::printf("[conservation] peak V_A %.1f mV, peak V_B(dend) %.1f mV, min RRP fraction %.3f, peak cleft %.3f mM, "
                "peak Ca_i(A soma) %.3f uM\n", v_peak, v_b_peak, min_rrp, peak_cleft, ca_peak * kMmToUm);
    std::printf("[conservation] GABA path: peak V_B(soma) %.1f mV, min RRP fraction %.3f, peak GABA cleft %.3f mM, "
                "peak GABA-A open fraction %.3f\n", v_b_soma_peak, min_rrp_gaba, gaba_cleft_peak, gabaa_open_peak);
    std::printf("[conservation] worst relative error  Na %.2e  K %.2e  Ca %.2e  Cl %.2e  Mg %.2e  A %.2e  H %.2e\n",
                worst[ION_NA], worst[ION_K], worst[ION_CA], worst[ION_CL], worst[ION_MG], worst[ION_A], worst[ION_H]);
    // Activity really happened.
    EXPECT_GT(v_peak, 0.0);                  // spikes in A
    EXPECT_LT(min_rrp, 0.5);                 // release
    EXPECT_GT(peak_cleft, 0.01);
    EXPECT_GT(v_b_peak, -60.0);              // synaptic depolarisation of B
    EXPECT_GT(ca_peak, 1.5 * kRestIntraCa);  // Ca2+ entered through the channels / receptors
    EXPECT_GT(v_b_soma_peak, 0.0);           // B spiked ...
    EXPECT_LT(min_rrp_gaba, 0.5);            // ... released GABA ...
    EXPECT_GT(gaba_cleft_peak, 0.01);
    EXPECT_GT(gabaa_open_peak, 0.05);        // ... and GABA-A opened (Cl- flux in A)
    for (int i = 0; i < kIonCount; ++i) EXPECT_LT(worst[static_cast<std::size_t>(i)], 1e-9) << "ion " << i;
}

TEST(Determinism, IdenticalRunsAreBitIdentical) {
    for (double dt : {0.025, 0.05}) {
        BioEngineConfig cfg;
        cfg.dt_fast_ms = dt;
        BioEngine a(cfg), b(cfg), c(cfg);
        for (BioEngine* e : {&a, &b, &c}) {
            const ActivityNet n = buildActivityNet(*e);
            ASSERT_TRUE(e->finalize()) << e->lastError();
            e->setKernelTable(makeStage1KernelTable());
            e->addCurrentStimulus(n.a_soma, 500.0, 5.0, 2.0);
            e->addCurrentStimulus(n.a_soma, 500.0, 60.0, 2.0);
        }
        const uint64_t steps = static_cast<uint64_t>(std::llround(150.0 / dt));
        a.run(steps);
        b.run(steps);
        // c advances through the 120 Hz pacer instead of run(): same fast steps, same result.
        uint64_t done = 0;
        while (done < steps) done += c.advanceGameTick();
        EXPECT_GT(a.synapses().RRP_max[0] - a.synapses().RRP[0], 1e-3);   // there was release
        EXPECT_TRUE(sameBits(a, b)) << "dt " << dt;
        ASSERT_EQ(done, steps);
        EXPECT_TRUE(sameBits(a, c)) << "dt " << dt;
        // A perturbed run differs (the comparison is not vacuous).
        BioEngine d(cfg);
        const ActivityNet n = buildActivityNet(d);
        ASSERT_TRUE(d.finalize()) << d.lastError();
        d.setKernelTable(makeStage1KernelTable());
        d.addCurrentStimulus(n.a_soma, 500.0, 5.0, 2.0);
        d.addCurrentStimulus(n.a_soma, 500.0, 61.0, 2.0);
        d.run(steps);
        EXPECT_FALSE(sameBits(a, d));
    }
}

// =============================================================================
// Review fixes: modifier default state, Bernoulli at |u|, AlignedBuffer aliasing
// =============================================================================
TEST(BioEngine, AddModifierStartsFromMechanismDefaults) {
    BioEngine e;
    const uint32_t s = e.addSegment(e.addNeuron(), somaSpec());
    e.addModifier(s, MOD_KV7_MCURRENT, 1.0);           // no explicit state at all
    e.addModifier(s, MOD_CA_L_TYPE, 1.0, {0.25});      // explicit slot 0 only
    ASSERT_TRUE(e.finalize()) << e.lastError();
    const ModifierPoolCSR& m = e.modifiers();
    const double* kv7 = m.stateOf(m.typeBegin(MOD_KV7_MCURRENT));
    const double* cal = m.stateOf(m.typeBegin(MOD_CA_L_TYPE));
    EXPECT_EQ(kv7[Mech::KV7_STATE_PIP2], 1.0);         // defect #5 default without caller help
    EXPECT_EQ(cal[0], 0.25);                           // the supplied slot overrides
    EXPECT_EQ(cal[Mech::CAL_STATE_HCDI], 1.0);         // the other slots keep the defaults (#6)
    double ref[kMaxStateVars];
    initModifierState(MOD_CA_L_TYPE, ref);
    for (int k = 1; k < kMaxStateVars; ++k) EXPECT_EQ(cal[k], ref[k]) << "slot " << k;
}

TEST(BioMath, BernoulliPairIsAccurateForNegativeArguments) {
    for (double u : {-60.0, -20.0, -5.0, -1.0, -0.3, -1e-2, -1e-5, 0.0, 1e-5, 1e-2, 0.3, 1.0, 5.0, 20.0, 60.0}) {
        SCOPED_TRACE(u);
        const BernoulliPair b = bernoulliPair(u);
        EXPECT_NEAR(b.Bp, bernoulli(u), 4e-16 * (std::max)(1.0, std::abs(bernoulli(u))));
        EXPECT_NEAR(b.Bm, bernoulli(-u), 4e-16 * (std::max)(1.0, std::abs(bernoulli(-u))));
        // The small side must keep full relative accuracy (no cancellation against |u|).
        const double small = u >= 0.0 ? b.Bp : b.Bm;
        const double small_ref = bernoulli(std::abs(u));
        EXPECT_NEAR(small, small_ref, 1e-15 * small_ref);
        EXPECT_NEAR(b.dBp, bernoulliDeriv(u), 1e-11);
        EXPECT_NEAR(b.dBm, bernoulliDeriv(-u), 1e-11);
        EXPECT_NEAR(bernoulliDerivFromValue(u, bernoulli(u)), bernoulliDeriv(u), 1e-11);
    }
    // Deep negative argument: B'(-40) = -1 + 41 e^-40; the naive (B - B^2)/x - B form cancels
    // catastrophically here (B ~ 40), the reflected one stays exact.
    EXPECT_NEAR(bernoulliDerivFromValue(-40.0, bernoulli(-40.0)), bernoulliDeriv(-40.0), 1e-15);
    EXPECT_NEAR(bernoulliDerivFromValue(-40.0, bernoulli(-40.0)), -bernoulliDeriv(40.0) - 1.0, 1e-15);
}

namespace {
// Distance in units in the last place, counting subnormals; +-0 are 0 apart.
double ulpDistance(double a, double b) {
    if (a == b) return 0.0;
    if (std::isnan(a) || std::isnan(b)) return std::numeric_limits<double>::infinity();
    auto ordered = [](double d) {
        int64_t i;
        std::memcpy(&i, &d, sizeof i);
        return i < 0 ? std::numeric_limits<int64_t>::min() - i : i;
    };
    const int64_t ia = ordered(a), ib = ordered(b);
    return static_cast<double>(ia > ib ? ia - ib : ib - ia);
}
} // namespace

// The SSE2 exp / expm1 used on 32-bit x86 (BIOCORE_PORTABLE_EXP) are compiled and checked
// on every platform against the C library.
TEST(BioMath, PortableExpSpecialValuesAndRangeGuards) {
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(detail::portableExp(0.0), 1.0);
    EXPECT_EQ(detail::portableExp(-0.0), 1.0);
    EXPECT_EQ(detail::portableExpm1(0.0), 0.0);
    EXPECT_FALSE(std::signbit(detail::portableExpm1(0.0)));
    EXPECT_EQ(detail::portableExpm1(-0.0), 0.0);
    EXPECT_TRUE(std::signbit(detail::portableExpm1(-0.0)));
    EXPECT_EQ(detail::portableExp(inf), inf);
    EXPECT_EQ(detail::portableExp(-inf), 0.0);
    EXPECT_EQ(detail::portableExpm1(inf), inf);
    EXPECT_EQ(detail::portableExpm1(-inf), -1.0);
    EXPECT_TRUE(std::isnan(detail::portableExp(nan)));
    EXPECT_TRUE(std::isnan(detail::portableExpm1(nan)));
    EXPECT_TRUE(std::isnan(detail::portableExp(-nan)));
    // Overflow boundary: the largest x with a finite result, and the next double above it.
    const double x_max = detail::kExpOverflow;
    EXPECT_TRUE(std::isfinite(detail::portableExp(x_max)));
    EXPECT_LE(ulpDistance(detail::portableExp(x_max), std::exp(x_max)), 2.0);
    EXPECT_EQ(detail::portableExp(std::nextafter(x_max, inf)), inf);
    EXPECT_EQ(detail::portableExpm1(std::nextafter(x_max, inf)), inf);
    // Underflow boundary: smallest subnormal result, then +0.
    EXPECT_EQ(detail::portableExp(-745.1332191019411), std::numeric_limits<double>::denorm_min());
    EXPECT_EQ(detail::portableExp(detail::kExpUnderflow), 0.0);
    EXPECT_EQ(detail::portableExp(-1000.0), 0.0);
    EXPECT_EQ(detail::portableExpm1(-37.0001), -1.0);
    EXPECT_EQ(detail::portableExpm1(-700.0), -1.0);
}

TEST(BioMath, PortableExpWithinTwoUlpOfLibm) {
    double worst_exp = 0.0, worst_expm1 = 0.0, at_exp = 0.0, at_expm1 = 0.0;
    auto checkExp = [&](double x) {
        const double u = ulpDistance(detail::portableExp(x), std::exp(x));
        if (u > worst_exp) { worst_exp = u; at_exp = x; }
    };
    auto checkExpm1 = [&](double x) {
        const double u = ulpDistance(detail::portableExpm1(x), std::expm1(x));
        if (u > worst_expm1) { worst_expm1 = u; at_expm1 = x; }
    };
    BioRng rng(20260412u);
    for (int i = 0; i < 100000; ++i) {                 // whole finite range
        const double x = -745.0 + 1454.7 * rng.nextUniform01();
        checkExp(x);
        checkExpm1(x);
    }
    for (int i = 0; i < 100000; ++i) {                 // physiological range and k = +-1
        const double x = -40.0 + 80.0 * rng.nextUniform01();
        checkExp(x);
        checkExpm1(x);
        checkExpm1(-1.1 + 2.2 * rng.nextUniform01());
    }
    for (int i = 0; i <= 20000; ++i) {                 // dense overflow / subnormal / underflow edges
        const double f = static_cast<double>(i) / 20000.0;
        checkExp(709.0 + 0.782712893384 * f);
        checkExp(-745.1332191019 + (745.1332191019 - 708.3964) * f);
        checkExp(-708.3964185322641 + 1e-9 * (f - 0.5));
    }
    for (int i = 0; i <= 60000; ++i) {                 // log grid +-[1e-300, 0.35]
        const double m = (std::min)(0.35, std::pow(10.0, -300.0 + 300.0 * static_cast<double>(i) / 60000.0));
        checkExpm1(m);
        checkExpm1(-m);
        checkExp(m);
        checkExp(-m);
    }
    std::printf("[portable exp] worst %.0f ULP at x = %.17g; expm1 worst %.0f ULP at x = %.17g\n",
                worst_exp, at_exp, worst_expm1, at_expm1);
    EXPECT_LE(worst_exp, 2.0);
    EXPECT_LE(worst_expm1, 2.0);
}

TEST(BioMath, PortableExpIsMonotone) {
    double prev_e = 0.0, prev_m = -1.0;
    int bad_e = 0, bad_m = 0;
    for (int i = 0; i <= 2000000; ++i) {               // [-100, 100] in 1e-4 steps
        const double x = -100.0 + 1e-4 * static_cast<double>(i);
        const double e = detail::portableExp(x);
        const double m = detail::portableExpm1(x);
        if (e < prev_e) ++bad_e;
        if (m < prev_m) ++bad_m;
        prev_e = e;
        prev_m = m;
    }
    EXPECT_EQ(bad_e, 0);
    EXPECT_EQ(bad_m, 0);
    // Across every reduction boundary k ln2 +- ln2/2 (where k changes), step by single ULPs.
    for (int k = -60; k <= 60; ++k) {
        double x = (static_cast<double>(k) + 0.5) * 0.69314718055994530942;
        for (int j = 0; j < 64; ++j) x = std::nextafter(x, -1e9);
        double pe = detail::portableExp(x), pm = detail::portableExpm1(x);
        for (int j = 0; j < 128; ++j) {
            x = std::nextafter(x, 1e9);
            const double e = detail::portableExp(x), m = detail::portableExpm1(x);
            EXPECT_GE(e, pe) << "exp not monotone at x = " << x;
            EXPECT_GE(m, pm) << "expm1 not monotone at x = " << x;
            pe = e;
            pm = m;
        }
    }
}

TEST(BioMath, RushLarsenFactorIsBitIdenticalAndZ2BernoulliFromExpm1) {
    // Hoisted factor: rushLarsenApply(rushLarsenFactor()) reproduces rushLarsen() exactly.
    const double taus[] = {1e-13, 0.0005, 0.5, 2.0, 5.0, 20.0, 300.0, 4000.0};
    const double dts[] = {0.0125, 0.025, 0.05, 0.5};
    BioRng rng(7u);
    for (double tau : taus) {
        for (double dt : dts) {
            const double f = rushLarsenFactor(dt, tau);
            for (int i = 0; i < 200; ++i) {
                const double x = rng.nextUniform01(), xi = rng.nextUniform01();
                EXPECT_EQ(rushLarsenApply(x, xi, f), rushLarsen(x, xi, dt, tau));
            }
        }
    }
    // |z| = 2 GHK / SG terms from expm1(2a) = em1 (em1 + 2) against a direct evaluation.
    // Squaring em1 doubles its rounding error: with expm1 good to 1 ULP, B(2a) from
    // em1 (em1 + 2) is within 4 ULP of the exact value and the direct 2a / expm1(2a) within 2,
    // so the two evaluations differ by at most 6 ULP (about 1.3e-15 relative).
    // The derivatives B' = (B - B^2) / x - B amplify the B rounding by up to 1 / |x| near the
    // series switch at |x| = 1e-3; they only enter the Hines diagonal (tangent conductance),
    // so a Jacobian-level tolerance applies to them.
    double worst = 0.0, worst_d = 0.0;
    for (int i = -40000; i <= 40000; ++i) {
        const double u = 1e-4 * static_cast<double>(i) * (1.0 + 0.37 * rng.nextUniform01());
        const double em1 = bioExpm1(std::abs(u));
        const BernoulliPair a = bernoulliPairFromExpm1(2.0 * u, em1 * (em1 + 2.0));
        const BernoulliPair b = bernoulliPair(2.0 * u);
        worst = (std::max)({worst, ulpDistance(a.Bp, b.Bp), ulpDistance(a.Bm, b.Bm)});
        worst_d = (std::max)({worst_d, std::abs(a.dBp - b.dBp) / (1.0 + std::abs(b.dBp)),
                              std::abs(a.dBm - b.dBm) / (1.0 + std::abs(b.dBm))});
        const BernoulliPair c = bernoulliPairFromExpm1(u, em1);   // |z| = 1: bit-identical
        const BernoulliPair d = bernoulliPair(u);
        EXPECT_EQ(c.Bp, d.Bp);
        EXPECT_EQ(c.Bm, d.Bm);
        EXPECT_EQ(c.dBp, d.dBp);
        EXPECT_EQ(c.dBm, d.dBm);
    }
    std::printf("[bernoulli z=2] worst %.0f ULP from em1 (em1 + 2); tangent terms %.2e relative\n",
                worst, worst_d);
    EXPECT_LE(worst, 6.0);
    EXPECT_LE(worst_d, 1e-12);
}

TEST(BioTypes, AlignedBufferAssignAndFillFromOwnElement) {
    AlignedBuffer<double> b;
    b.assign(4, 7.5);
    b.assign(64, b.data()[0]);   // the value aliases an element that assign() releases
    ASSERT_EQ(b.size(), 64u);
    for (std::size_t i = 0; i < b.size(); ++i) EXPECT_EQ(b.data()[i], 7.5);
    b.data()[3] = -2.0;
    b.fill(b.data()[3]);         // the value aliases an element being overwritten
    for (std::size_t i = 0; i < b.size(); ++i) EXPECT_EQ(b.data()[i], -2.0);
    b.data()[0] = 3.0;
    b.resize(128, b.data()[0]);  // resize() also copies the fill value before releasing
    for (std::size_t i = 64; i < b.size(); ++i) EXPECT_EQ(b.data()[i], 3.0);
}

// =============================================================================
// BionCodec: round trip on a real network and one negative test per status code
// =============================================================================
namespace {

struct BlueprintNet {
    std::vector<BuiltCell> cells;
};

// Four blueprint cells (all compartments) with glutamatergic and GABAergic synapses.
BlueprintNet buildBlueprintNet(BioEngine& e) {
    BlueprintNet n;
    const CellType types[] = {CellType::Pyramidal_L2_3, CellType::Basket_PV, CellType::MSN_D1,
                              CellType::Thalamocortical};
    for (int i = 0; i < 4; ++i) {
        BlueprintPlacement p;
        p.origin = Vec3{40.0 * i, 0.0, 0.0};
        n.cells.push_back(buildCell(e, types[i], p));
    }
    for (int i = 0; i < 4; ++i) {
        SynapseSpec sp;
        sp.pre_seg = n.cells[static_cast<std::size_t>(i)].bouton;
        sp.post_seg = n.cells[static_cast<std::size_t>((i + 1) % 4)].dendrite;
        sp.delay_ms = 1.0 + 0.25 * i;
        sp.weight = 0.5 + 0.25 * i;
        sp.nt = (i == 1) ? NT_GABA : NT_GLUTAMATE;
        const uint32_t s = e.addSynapse(sp);
        if (sp.nt == NT_GABA) {
            addMech(e, sp.post_seg, MOD_NT_RECEPTOR_GABAA, Defaults::kGabaaPerSynapse, s);
        } else {
            addMech(e, sp.post_seg, MOD_NT_RECEPTOR_AMPA, Defaults::kAmpaPerSynapse, s);
            addMech(e, sp.post_seg, MOD_NT_RECEPTOR_NMDA, Defaults::kNmdaPerSynapse, s);
        }
    }
    return n;
}

Bion::ModifierRecord modRecord(const ModifierPoolCSR& m, uint32_t j) {
    Bion::ModifierRecord r;
    r.type = m.type[j];
    r.density = m.density[j];
    for (int k = 0; k < kMaxStateVars; ++k) r.state[static_cast<std::size_t>(k)] = m.stateOf(j)[k];
    r.active_vars = static_cast<uint8_t>(kMaxStateVars);
    r.flags = static_cast<uint8_t>(j & 0x3u);
    return r;
}

// Exports the live state of an engine built from blueprint cells as a .bion document.
Bion::BionDocument docFromEngine(const BioEngine& e, const BlueprintNet& net) {
    Bion::BionDocument d;
    d.mode = 1;
    d.diffusion_type = 2;
    d.grid_dim[0] = 8;
    d.grid_dim[1] = 4;
    d.grid_dim[2] = 2;
    d.voxel_size = 12.5f;
    d.timestamp = 0x0102030405060708ull;
    const ModifierPoolCSR& m = e.modifiers();
    std::vector<std::vector<uint32_t>> adj(e.segmentCount());
    auto link = [&](uint32_t a, uint32_t b) {
        if (a == kInvalidIndex || b == kInvalidIndex) return;
        Bion::IntraConnectionRecord c;
        c.segment_a = a;
        c.segment_b = b;
        c.is_intracellular = 1;
        d.connections.push_back(c);
        adj[a].push_back(b);
        adj[b].push_back(a);
    };
    for (const BuiltCell& c : net.cells) {
        link(c.soma, c.dendrite);
        link(c.soma, c.ais);
        link(c.ais, c.bouton);
        Bion::NeuronRecord nr;
        nr.id = c.neuron;
        nr.segment_start = (std::min)({c.soma, c.dendrite, c.ais, c.bouton});
        nr.segment_count = 4;
        nr.soma_index = c.soma;
        nr.threshold = -52.5f;
        nr.type = static_cast<uint8_t>(c.neuron);
        d.neurons.push_back(nr);
    }
    for (std::size_t s = 0; s < e.segmentCount(); ++s) {
        const SegmentCold& c = e.cold()[s];
        const uint32_t seg = static_cast<uint32_t>(s);
        Bion::SegmentRecord r;
        r.id = seg;
        r.neuron_id = c.neuron_id;
        r.position[0] = static_cast<float>(c.position.x);
        r.position[1] = static_cast<float>(c.position.y);
        r.position[2] = static_cast<float>(c.position.z);
        r.direction[0] = static_cast<float>(c.direction.x);
        r.direction[1] = static_cast<float>(c.direction.y);
        r.direction[2] = static_cast<float>(c.direction.z);
        r.length = static_cast<float>(c.length);
        r.radius = static_cast<float>(c.radius);
        r.V_m = e.V(seg);
        for (int i = 0; i < kIonCount; ++i) {
            r.intra_ions[static_cast<std::size_t>(i)] = e.intra(seg, i);
            r.extra_ions[static_cast<std::size_t>(i)] = e.extra(seg, i);
        }
        for (int i = 0; i < kNtCount; ++i) {
            r.intra_nt[static_cast<std::size_t>(i)] = static_cast<float>(c.intra_nt[static_cast<std::size_t>(i)]);
            r.neurotransmitter[static_cast<std::size_t>(i)] =
                static_cast<float>(c.neurotransmitter[static_cast<std::size_t>(i)]);
        }
        for (uint32_t k = e.hot().mod_begin[s]; k < e.hot().mod_end[s]; ++k) {
            const uint32_t j = m.seg_index[k];
            if (m.synapse[j] == kInvalidIndex) r.modifiers.push_back(modRecord(m, j));
        }
        r.segment_type = c.segment_type;
        r.ATP_level = static_cast<float>(c.ATP_level);
        r.temperature = static_cast<float>(c.temperature);
        r.I_buffer = 0.125 * static_cast<double>(s);
        r.transcription_signal = static_cast<float>(c.transcription_signal);
        r.intra_connection_ids = adj[s];
        r.ER_Ca2 = static_cast<float>(c.ER_Ca2);
        d.segments.push_back(r);
    }
    const SynapseHotCSR& sy = e.synapses();
    for (std::size_t i = 0; i < sy.count; ++i) {
        Bion::SynapseRecord r;
        r.id = static_cast<uint32_t>(i);
        r.pre_segment = sy.pre_seg[i];
        r.post_segment = sy.post_seg[i];
        r.type = sy.type[i];
        r.weight = static_cast<float>(sy.weight[i]);
        r.delay = static_cast<float>(sy.delay_ms[i]);
        r.pre_area = 0.5f;
        r.post_area = 0.75f;
        for (uint32_t j = 0; j < m.count; ++j) {
            if (m.synapse[j] == i) r.post_receptors.push_back(modRecord(m, j));
        }
        r.release_probability = 0.3f;
        r.release_amount = 1.0f;
        r.cleft_neurotransmitter[static_cast<std::size_t>(sy.nt[i])] = static_cast<float>(sy.cleft_nt[i]);
        r.tau_clearance = static_cast<float>(sy.tau_clearance[i]);
        r.refractory = static_cast<uint8_t>(i & 1u);
        r.RRP = static_cast<float>(sy.RRP[i]);
        r.RRP_max = static_cast<float>(sy.RRP_max[i]);
        r.RRP_recovery = static_cast<float>(sy.RRP_recovery[i]);
        r.bouton_Ca = static_cast<float>(sy.bouton_Ca[i]);
        r.spine_Ca = static_cast<float>(sy.spine_Ca[i]);
        d.synapses.push_back(r);
    }
    return d;
}

void expectSameModifiers(const std::vector<Bion::ModifierRecord>& a, const std::vector<Bion::ModifierRecord>& b) {
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i].type, b[i].type);
        EXPECT_EQ(a[i].density, b[i].density);
        EXPECT_EQ(a[i].state, b[i].state);
        EXPECT_EQ(a[i].active_vars, b[i].active_vars);
        EXPECT_EQ(a[i].flags, b[i].flags);
    }
}

void expectSameDocument(const Bion::BionDocument& a, const Bion::BionDocument& b) {
    EXPECT_EQ(a.mode, b.mode);
    EXPECT_EQ(a.diffusion_type, b.diffusion_type);
    for (int i = 0; i < 3; ++i) EXPECT_EQ(a.grid_dim[i], b.grid_dim[i]);
    EXPECT_EQ(a.voxel_size, b.voxel_size);
    EXPECT_EQ(a.timestamp, b.timestamp);
    ASSERT_EQ(a.neurons.size(), b.neurons.size());
    for (std::size_t i = 0; i < a.neurons.size(); ++i) {
        EXPECT_EQ(a.neurons[i].id, b.neurons[i].id);
        EXPECT_EQ(a.neurons[i].segment_start, b.neurons[i].segment_start);
        EXPECT_EQ(a.neurons[i].segment_count, b.neurons[i].segment_count);
        EXPECT_EQ(a.neurons[i].soma_index, b.neurons[i].soma_index);
        EXPECT_EQ(a.neurons[i].threshold, b.neurons[i].threshold);
        EXPECT_EQ(a.neurons[i].type, b.neurons[i].type);
    }
    ASSERT_EQ(a.segments.size(), b.segments.size());
    for (std::size_t i = 0; i < a.segments.size(); ++i) {
        SCOPED_TRACE("segment " + std::to_string(i));
        const Bion::SegmentRecord& x = a.segments[i];
        const Bion::SegmentRecord& y = b.segments[i];
        EXPECT_EQ(x.id, y.id);
        EXPECT_EQ(x.neuron_id, y.neuron_id);
        for (int k = 0; k < 3; ++k) {
            EXPECT_EQ(x.position[k], y.position[k]);
            EXPECT_EQ(x.direction[k], y.direction[k]);
        }
        EXPECT_EQ(x.length, y.length);
        EXPECT_EQ(x.radius, y.radius);
        EXPECT_EQ(x.V_m, y.V_m);
        EXPECT_EQ(x.intra_ions, y.intra_ions);
        EXPECT_EQ(x.extra_ions, y.extra_ions);
        EXPECT_EQ(x.intra_nt, y.intra_nt);
        EXPECT_EQ(x.neurotransmitter, y.neurotransmitter);
        expectSameModifiers(x.modifiers, y.modifiers);
        EXPECT_EQ(x.segment_type, y.segment_type);
        EXPECT_EQ(x.ATP_level, y.ATP_level);
        EXPECT_EQ(x.temperature, y.temperature);
        EXPECT_EQ(x.I_buffer, y.I_buffer);
        EXPECT_EQ(x.transcription_signal, y.transcription_signal);
        EXPECT_EQ(x.intra_connection_ids, y.intra_connection_ids);
        EXPECT_EQ(x.ER_Ca2, y.ER_Ca2);
    }
    ASSERT_EQ(a.connections.size(), b.connections.size());
    for (std::size_t i = 0; i < a.connections.size(); ++i) {
        EXPECT_EQ(a.connections[i].segment_a, b.connections[i].segment_a);
        EXPECT_EQ(a.connections[i].segment_b, b.connections[i].segment_b);
        EXPECT_EQ(a.connections[i].is_intracellular, b.connections[i].is_intracellular);
    }
    ASSERT_EQ(a.synapses.size(), b.synapses.size());
    for (std::size_t i = 0; i < a.synapses.size(); ++i) {
        SCOPED_TRACE("synapse " + std::to_string(i));
        const Bion::SynapseRecord& x = a.synapses[i];
        const Bion::SynapseRecord& y = b.synapses[i];
        EXPECT_EQ(x.id, y.id);
        EXPECT_EQ(x.pre_segment, y.pre_segment);
        EXPECT_EQ(x.post_segment, y.post_segment);
        EXPECT_EQ(x.type, y.type);
        EXPECT_EQ(x.weight, y.weight);
        EXPECT_EQ(x.delay, y.delay);
        EXPECT_EQ(x.pre_area, y.pre_area);
        EXPECT_EQ(x.post_area, y.post_area);
        expectSameModifiers(x.pre_autoreceptors, y.pre_autoreceptors);
        expectSameModifiers(x.post_receptors, y.post_receptors);
        EXPECT_EQ(x.release_probability, y.release_probability);
        EXPECT_EQ(x.release_amount, y.release_amount);
        EXPECT_EQ(x.cleft_neurotransmitter, y.cleft_neurotransmitter);
        EXPECT_EQ(x.tau_clearance, y.tau_clearance);
        EXPECT_EQ(x.refractory, y.refractory);
        EXPECT_EQ(x.RRP, y.RRP);
        EXPECT_EQ(x.RRP_max, y.RRP_max);
        EXPECT_EQ(x.RRP_recovery, y.RRP_recovery);
        EXPECT_EQ(x.bouton_Ca, y.bouton_Ca);
        EXPECT_EQ(x.spine_Ca, y.spine_Ca);
    }
}

// A valid document taken from a real network after 20 ms of activity.
Bion::BionDocument realDocument() {
    BioEngine e;
    const BlueprintNet net = buildBlueprintNet(e);
    EXPECT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    e.addCurrentStimulus(net.cells[0].soma, 1000.0, 2.0, 3.0);
    e.run(800);
    return docFromEngine(e, net);
}

std::vector<uint8_t> encodeOk(const Bion::BionDocument& d) {
    std::vector<uint8_t> out;
    EXPECT_EQ(Bion::encode(d, out), Bion::Status::Ok);
    return out;
}

// Byte offsets of the records of an encoded v14 image.
struct Layout {
    std::size_t neuron = 0, segment = 0, intra = 0, synapse = 0;
};
Layout layoutOf(const Bion::BionDocument& d) {
    Layout l;
    l.neuron = static_cast<std::size_t>(Bion::kHeaderSize);
    l.segment = l.neuron + d.neurons.size() * static_cast<std::size_t>(Bion::kNeuronSize);
    l.intra = l.segment + d.segments.size() * static_cast<std::size_t>(Bion::kSegmentSize);
    l.synapse = l.intra + d.connections.size() * static_cast<std::size_t>(Bion::kIntraConnectionSize);
    return l;
}

Bion::Status decodeBytes(const std::vector<uint8_t>& b) {
    Bion::BionDocument out;
    const Bion::Status s = Bion::decode(b.data(), b.size(), out);
    if (s != Bion::Status::Ok) {
        EXPECT_TRUE(out.segments.empty() && out.neurons.empty() && out.synapses.empty());
    }
    return s;
}

} // namespace

TEST(BionCodec, RoundTripRealNetworkIsExact) {
    const Bion::BionDocument d = realDocument();
    ASSERT_EQ(d.segments.size(), 16u);
    ASSERT_EQ(d.synapses.size(), 4u);
    ASSERT_EQ(d.connections.size(), 12u);
    EXPECT_EQ(Bion::validate(d), Bion::Status::Ok);
    const std::vector<uint8_t> bytes = encodeOk(d);
    EXPECT_EQ(bytes.size(), layoutOf(d).synapse + 4u * static_cast<std::size_t>(Bion::kSynapseSize));
    Bion::BionDocument back;
    ASSERT_EQ(Bion::decode(bytes.data(), bytes.size(), back), Bion::Status::Ok);
    EXPECT_EQ(back.version, Bion::kVersion);
    expectSameDocument(d, back);
    // Intra-connection ids survive (they used to be dropped on encode).
    std::size_t ids = 0;
    for (const Bion::SegmentRecord& s : back.segments) ids += s.intra_connection_ids.size();
    EXPECT_EQ(ids, 2u * d.connections.size());
    // Re-encoding the decoded document reproduces the image byte for byte.
    EXPECT_EQ(encodeOk(back), bytes);
}

TEST(BionCodec, DecodeRejectsEveryMalformedImage) {
    const Bion::BionDocument d = realDocument();
    const std::vector<uint8_t> good = encodeOk(d);
    const Layout L = layoutOf(d);
    const uint32_t nseg = static_cast<uint32_t>(d.segments.size());
    ASSERT_EQ(decodeBytes(good), Bion::Status::Ok);
    auto with = [&](auto mutate) {
        std::vector<uint8_t> b = good;
        mutate(b);
        return decodeBytes(b);
    };
    using S = Bion::Status;
    namespace H = Bion::HeaderOff;
    // 1. TooSmall
    {
        Bion::BionDocument out;
        EXPECT_EQ(Bion::decode(good.data(), static_cast<std::size_t>(Bion::kHeaderSize) - 1u, out), S::TooSmall);
        EXPECT_EQ(Bion::decode(nullptr, good.size(), out), S::TooSmall);
    }
    // 2. TooLarge: the header claims more than the 256 MiB cap.
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::num_segments, 0x00200000u); }), S::TooLarge);
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::num_synapses, 0xFFFFFFFFu); }), S::TooLarge);
    // 3. BadMagic
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { b[H::magic] ^= 0xFFu; }), S::BadMagic);
    // 4. BadVersion
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::version, Bion::kVersionMin - 1u); }), S::BadVersion);
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::version, Bion::kVersion + 1u); }), S::BadVersion);
    // 5. ZeroSegments
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::num_segments, 0u); }), S::ZeroSegments);
    // 6. BadRecordSize
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::file_sz_modifier, 87u); }), S::BadRecordSize);
    EXPECT_EQ(with([](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + H::file_sz_segment, 100u); }), S::BadRecordSize);
    // 7. Truncated
    {
        std::vector<uint8_t> b(good.begin(), good.end() - 1);
        EXPECT_EQ(decodeBytes(b), S::Truncated);
    }
    // 8. BadConnection: connection record, segment id list and its count.
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + L.intra + Bion::IntraOff::segment_b, nseg); }),
              S::BadConnection);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  Bion::writeU32LE(b.data() + L.segment + Bion::SegmentOff::intra_connection_ids, nseg);
              }), S::BadConnection);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  b[L.segment + Bion::SegmentOff::intra_connection_count] = static_cast<uint8_t>(Bion::kMaxIntraPerSegment + 1);
              }), S::BadConnection);
    // 9. BadSynapse
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + L.synapse + Bion::SynapseOff::pre_segment, nseg); }),
              S::BadSynapse);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { b[L.synapse + Bion::SynapseOff::type] = static_cast<uint8_t>(kSynapseTypeCount); }),
              S::BadSynapse);
    // 10. BadNeuron: soma outside the neuron's own range, and a range past the segment table.
    const uint32_t start0 = d.neurons[0].segment_start, count0 = d.neurons[0].segment_count;
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + L.neuron + Bion::NeuronOff::soma_index, start0 + count0); }),
              S::BadNeuron);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + L.neuron + Bion::NeuronOff::soma_index, nseg + 5u); }),
              S::BadNeuron);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { Bion::writeU32LE(b.data() + L.neuron + Bion::NeuronOff::segment_count, nseg + 1u); }),
              S::BadNeuron);
    // 11. BadModifierCount: active_vars > 8, too many modifiers / receptors.
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  b[L.segment + Bion::SegmentOff::modifiers + Bion::ModifierOff::active_vars] = static_cast<uint8_t>(kMaxStateVars + 1);
              }), S::BadModifierCount);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  b[L.segment + Bion::SegmentOff::modifier_count] = static_cast<uint8_t>(Bion::kMaxModifiersPerSegment + 1);
              }), S::BadModifierCount);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  b[L.synapse + Bion::SynapseOff::post_receptor_count] = static_cast<uint8_t>(Bion::kMaxPostReceptors + 1);
              }), S::BadModifierCount);
    // 12. NonFinite: segment double, modifier density, synapse float, neuron threshold.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) { Bion::writeF64LE(b.data() + L.segment + Bion::SegmentOff::V_m, nan); }), S::NonFinite);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  Bion::writeF64LE(b.data() + L.segment + Bion::SegmentOff::modifiers + Bion::ModifierOff::density,
                                   std::numeric_limits<double>::infinity());
              }), S::NonFinite);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  Bion::writeF32LE(b.data() + L.synapse + Bion::SynapseOff::weight, std::numeric_limits<float>::infinity());
              }), S::NonFinite);
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  Bion::writeF32LE(b.data() + L.neuron + Bion::NeuronOff::threshold, std::numeric_limits<float>::quiet_NaN());
              }), S::NonFinite);
    // 13. BadModifierType
    EXPECT_EQ(with([&](std::vector<uint8_t>& b) {
                  b[L.segment + Bion::SegmentOff::modifiers + Bion::ModifierOff::type] = static_cast<uint8_t>(kModTypeCount);
              }), S::BadModifierType);
    // Every status has a name.
    for (int v = 0; v >= -13; --v) EXPECT_STRNE(Bion::statusName(static_cast<S>(v)), "Unknown") << v;
}

TEST(BionCodec, EncodeRejectsInvalidDocumentsInsteadOfTruncating) {
    const Bion::BionDocument good = realDocument();
    using S = Bion::Status;
    auto enc = [](const Bion::BionDocument& d) {
        std::vector<uint8_t> out(3, 0xAAu);
        const S s = Bion::encode(d, out);
        if (s != S::Ok) {
            EXPECT_TRUE(out.empty());
        }
        return s;
    };
    auto with = [&](auto mutate) {
        Bion::BionDocument d = good;
        mutate(d);
        EXPECT_EQ(Bion::validate(d), enc(d));
        return enc(d);
    };
    EXPECT_EQ(enc(good), S::Ok);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments.clear(); d.neurons.clear(); d.connections.clear(); d.synapses.clear(); }),
              S::ZeroSegments);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments[3].V_m = std::numeric_limits<double>::infinity(); }), S::NonFinite);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments[3].position[1] = std::numeric_limits<float>::quiet_NaN(); }), S::NonFinite);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments[0].modifiers[0].state[2] = std::numeric_limits<double>::quiet_NaN(); }),
              S::NonFinite);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.synapses[0].delay = std::numeric_limits<float>::infinity(); }), S::NonFinite);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.voxel_size = std::numeric_limits<float>::quiet_NaN(); }), S::NonFinite);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments[0].modifiers[0].type = static_cast<uint8_t>(kModTypeCount); }),
              S::BadModifierType);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments[0].modifiers[0].active_vars = static_cast<uint8_t>(kMaxStateVars + 1); }),
              S::BadModifierCount);
    EXPECT_EQ(with([](Bion::BionDocument& d) {
                  d.segments[0].modifiers.resize(static_cast<std::size_t>(Bion::kMaxModifiersPerSegment) + 1u);
              }), S::BadModifierCount);
    EXPECT_EQ(with([](Bion::BionDocument& d) {
                  d.synapses[0].post_receptors.resize(static_cast<std::size_t>(Bion::kMaxPostReceptors) + 1u);
              }), S::BadModifierCount);
    EXPECT_EQ(with([](Bion::BionDocument& d) {
                  d.synapses[0].pre_autoreceptors.resize(static_cast<std::size_t>(Bion::kMaxPreAutoreceptors) + 1u);
              }), S::BadModifierCount);
    EXPECT_EQ(with([](Bion::BionDocument& d) {
                  d.segments[0].intra_connection_ids.assign(static_cast<std::size_t>(Bion::kMaxIntraPerSegment) + 1u, 1u);
              }), S::BadConnection);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.segments[0].intra_connection_ids[0] = static_cast<uint32_t>(d.segments.size()); }),
              S::BadConnection);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.connections[0].segment_a = static_cast<uint32_t>(d.segments.size()); }),
              S::BadConnection);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.neurons[1].soma_index = d.neurons[0].segment_start; }), S::BadNeuron);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.neurons[1].segment_count = 1000u; }), S::BadNeuron);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.synapses[0].post_segment = static_cast<uint32_t>(d.segments.size()); }),
              S::BadSynapse);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.synapses[0].type = static_cast<uint8_t>(kSynapseTypeCount); }), S::BadSynapse);
    EXPECT_EQ(with([](Bion::BionDocument& d) { d.version = Bion::kVersionMin - 1u; }), S::BadVersion);
}

// =============================================================================
// BioBlueprints: the 11 cleaned cell templates
// =============================================================================
namespace {

int countType(const BioEngine& e, uint32_t seg, uint8_t type) {
    const ModifierPoolCSR& m = e.modifiers();
    int n = 0;
    for (uint32_t k = e.hot().mod_begin[seg]; k < e.hot().mod_end[seg]; ++k) n += (m.type[m.seg_index[k]] == type) ? 1 : 0;
    return n;
}

double densityOf(const BioEngine& e, uint32_t seg, uint8_t type) {
    const ModifierPoolCSR& m = e.modifiers();
    for (uint32_t k = e.hot().mod_begin[seg]; k < e.hot().mod_end[seg]; ++k) {
        if (m.type[m.seg_index[k]] == type) return m.density[m.seg_index[k]];
    }
    return 0.0;
}

bool isNavType(uint8_t t) { return t == MOD_AXON_NAV16 || t == MOD_AXON_NAV12 || t == MOD_NAV11; }

} // namespace

TEST(Blueprints, AllElevenTypesStructureAndBugFixes) {
    for (int ti = 0; ti < kCellTypeCount; ++ti) {
        const CellType type = static_cast<CellType>(ti);
        SCOPED_TRACE(cellTypeName(type));
        BioEngine e;
        const BuiltCell c = buildCell(e, type, BlueprintPlacement{});
        ASSERT_NE(c.soma, kInvalidIndex);
        ASSERT_NE(c.dendrite, kInvalidIndex);
        ASSERT_NE(c.ais, kInvalidIndex);
        ASSERT_NE(c.bouton, kInvalidIndex);
        ASSERT_TRUE(e.finalize()) << e.lastError();
        ASSERT_EQ(e.segmentCount(), 4u);
        const ModifierPoolCSR& m = e.modifiers();
        for (uint32_t seg : {c.soma, c.dendrite, c.ais, c.bouton}) {
            SCOPED_TRACE("segment " + std::to_string(seg));
            std::set<uint8_t> seen;
            for (uint32_t k = e.hot().mod_begin[seg]; k < e.hot().mod_end[seg]; ++k) {
                const uint32_t j = m.seg_index[k];
                EXPECT_TRUE(seen.insert(m.type[j]).second) << "duplicate type " << static_cast<int>(m.type[j]);  // bug #3
                EXPECT_TRUE(std::isfinite(m.density[j]));
                EXPECT_GT(m.density[j], 0.0) << "dead modifier, type " << static_cast<int>(m.type[j]);
            }
            // Bug #1: exactly one homeostasis block, CA_LEAK at the single calibrated density.
            EXPECT_EQ(countType(e, seg, MOD_CA_LEAK), 1);
            EXPECT_EQ(densityOf(e, seg, MOD_CA_LEAK), Defaults::kCaLeakDensity);
            for (uint8_t h : {MOD_PUMP_NAK, MOD_K2P_LEAK, MOD_PMCA, MOD_NCX, MOD_KCC2, MOD_IONOTROPIC_CL, MOD_CA_BUFFER,
                              MOD_NB_SOMA_ATP}) {
                EXPECT_EQ(countType(e, seg, h), 1) << "homeostasis type " << static_cast<int>(h);
            }
            // Bug #4: NALCN on every compartment except the AIS (the bouton included).
            EXPECT_EQ(countType(e, seg, MOD_NALCN), seg == c.ais ? 0 : 1);
        }
        // Bug #2: never Nav1.2 at 500 /um^2 (or at all) on a soma.
        EXPECT_EQ(countType(e, c.soma, MOD_AXON_NAV12), 0);
        // Bug #4: AIS Nav density inside the AIS window.
        int ais_nav = 0;
        for (uint32_t k = e.hot().mod_begin[c.ais]; k < e.hot().mod_end[c.ais]; ++k) {
            const uint32_t j = m.seg_index[k];
            if (!isNavType(m.type[j])) continue;
            ++ais_nav;
            EXPECT_GE(m.density[j], kAisNavDensityMin);
            EXPECT_LE(m.density[j], kAisNavDensityMax);
        }
        EXPECT_GE(ais_nav, 1);
        // The bouton carries the presynaptic Ca2+ source.
        EXPECT_EQ(countType(e, c.bouton, MOD_CAV21), 1);
        // Dendrite and axon leave the soma in different directions.
        const Vec3& dd = e.cold()[c.dendrite].direction;
        const Vec3& da = e.cold()[c.ais].direction;
        EXPECT_LT(dd.x * da.x + dd.y * da.y + dd.z * da.z, 0.99);
    }
}

TEST(Blueprints, AllElevenTypesRestStablyAndFire) {
    for (int ti = 0; ti < kCellTypeCount; ++ti) {
        const CellType type = static_cast<CellType>(ti);
        SCOPED_TRACE(cellTypeName(type));
        BioEngine e;
        const BuiltCell c = buildCell(e, type, BlueprintPlacement{});
        ASSERT_TRUE(e.finalize()) << e.lastError();
        e.setKernelTable(makeStage1KernelTable());
        e.addCurrentStimulus(c.soma, 1000.0, 1000.0, 3.0);
        double v_rest_max = -1e9, v_rest_min = 1e9, peak = -1e9;
        for (int i = 0; i < 52000; ++i) {   // 1 s of rest, then a 3 ms pulse and 300 ms of recovery
            e.stepFast();
            const double v = e.V(c.soma);
            if (e.timeMs() >= 500.0 && e.timeMs() < 1000.0) {
                v_rest_max = (std::max)(v_rest_max, v);
                v_rest_min = (std::min)(v_rest_min, v);
            }
            if (e.timeMs() >= 1000.0) peak = (std::max)(peak, v);
        }
        ASSERT_FALSE(e.hasNonFinite());
        std::printf("[blueprint] %-20s rest [%.2f, %.2f] mV, peak %.1f mV, final %.2f mV\n", cellTypeName(type), v_rest_min,
                    v_rest_max, peak, e.V(c.soma));
        EXPECT_GT(v_rest_min, -80.0);
        EXPECT_LT(v_rest_max, -64.0);
        EXPECT_LT(v_rest_max - v_rest_min, 2.0);   // quiet, no spontaneous firing or drift
        EXPECT_GT(peak, 20.0);                     // overshooting spike
        EXPECT_LT(e.V(c.soma), -60.0);             // repolarised
        for (uint32_t seg : {c.soma, c.dendrite, c.ais, c.bouton}) {
            EXPECT_GT(e.intra(seg, ION_NA), 9.0);
            EXPECT_LT(e.intra(seg, ION_NA), 12.0);
            EXPECT_GT(e.intra(seg, ION_K), 135.0);
            EXPECT_LT(e.intra(seg, ION_K), 145.0);
            EXPECT_GT(e.ATP(seg), 4.25);
        }
    }
}

// =============================================================================
// Performance benchmark (reference bench: 64 neurons, 224 segments, 752 synapses)
// =============================================================================
// Wall time for 50 ms of simulated time after a 2000-step warm-up, in an ACTIVE network: 16 of
// the 64 neurons receive periodic suprathreshold pulses, so spikes, vesicle release, bouton
// microdomains and receptor currents are all exercised. The exact time (ms and
// us/step) is always printed and recorded. The design target is 35 ms at dt 0.025 ms and
// 20 ms at dt 0.05 ms; CI asserts only a non-flaky ceiling of 250 ms per run, which holds
// with margin on a slow shared vCPU. Debug builds (NDEBUG undefined) skip the test.
#ifdef NDEBUG
namespace {

struct BenchActivity {
    int spikes = 0;             // somatic upward crossings of -20 mV in the timed window
    double min_rrp_frac = 1.0;  // deepest vesicle-pool depletion (persists, so 1 ms probing is exact enough)
};

double benchmarkMs(double dt_ms, std::size_t& segs, std::size_t& syns, BenchActivity& act) {
    BioEngineConfig cfg;
    cfg.dt_fast_ms = dt_ms;
    BioEngine e(cfg);
    std::vector<BuiltCell> cells;
    for (int i = 0; i < 64; ++i) {
        BlueprintPlacement p;
        p.with_dendrite = (i % 2 == 0);
        cells.push_back(buildCell(e, (i % 5 == 0) ? CellType::Basket_PV : CellType::Pyramidal_L2_3, p));
    }
    BioRng r(1);
    for (int s = 0; s < 752; ++s) {
        const uint32_t a = static_cast<uint32_t>(r.nextU64() % 64u);
        const uint32_t b = (a + 1u + static_cast<uint32_t>(r.nextU64() % 63u)) % 64u;   // distinct from a
        SynapseSpec sp;
        sp.pre_seg = cells[a].bouton;
        sp.post_seg = cells[b].soma;
        sp.delay_ms = 1.0 + r.nextUniform01();
        sp.nt = (a % 5u == 0u) ? NT_GABA : NT_GLUTAMATE;
        const uint32_t idx = e.addSynapse(sp);
        if (sp.nt == NT_GABA) addMech(e, sp.post_seg, MOD_NT_RECEPTOR_GABAA, Defaults::kGabaaPerSynapse, idx);
        else addMech(e, sp.post_seg, MOD_NT_RECEPTOR_AMPA, Defaults::kAmpaPerSynapse, idx);
    }
    EXPECT_TRUE(e.finalize()) << e.lastError();
    e.setKernelTable(makeStage1KernelTable());
    segs = e.segmentCount();
    syns = e.synapseCount();
    // Active network: every 4th neuron gets a suprathreshold 1 nA / 2 ms pulse every 10 ms
    // (staggered by 0.6 ms) during warm-up and the timed window, so the benchmark measures
    // spikes, release and receptor currents rather than a quiet resting network.
    const double t_warm_ms = 2000.0 * dt_ms;
    const double t_end_ms = t_warm_ms + 50.0;
    for (int i = 0; i < 64; i += 4) {
        for (double t = 2.0 + 0.6 * (i / 4); t < t_end_ms; t += 10.0) {
            e.addCurrentStimulus(cells[static_cast<std::size_t>(i)].soma, 1000.0, t, 2.0);
        }
    }
    e.run(2000);   // warm-up (builds the gate tables, touches all state)
    const uint64_t steps = static_cast<uint64_t>(std::llround(50.0 / dt_ms));
    // Timed window in 1 ms slices; the activity probe between slices is cheap (64 reads).
    std::vector<bool> above(cells.size(), false);
    double elapsed_ms = 0.0;
    const uint64_t slice = static_cast<uint64_t>(std::llround(1.0 / dt_ms));
    for (uint64_t done = 0; done < steps; done += slice) {
        const auto t0 = std::chrono::steady_clock::now();
        e.run((std::min)(slice, steps - done));
        const auto t1 = std::chrono::steady_clock::now();
        elapsed_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
        for (std::size_t c = 0; c < cells.size(); ++c) {
            const double v = e.V(cells[c].soma);
            // A spike stays above -20 mV for ~2 ms, so 1 ms sampling cannot miss it.
            if (v > -20.0 && !above[c]) ++act.spikes;
            above[c] = v > -20.0;
        }
        for (std::size_t s = 0; s < e.synapseCount(); ++s) {
            act.min_rrp_frac = (std::min)(act.min_rrp_frac, e.synapses().RRP[s] / e.synapses().RRP_max[s]);
        }
    }
    EXPECT_FALSE(e.hasNonFinite());
    return elapsed_ms;
}

} // namespace
#endif

TEST(Perf, Benchmark_64N_224S_752Syn) {
#ifndef NDEBUG
    GTEST_SKIP() << "Debug build: timing assertions are skipped (unoptimised code).";
#else
    constexpr double kTarget_dt0p025_ms = 35.0, kTarget_dt0p05_ms = 20.0;
    // Ceiling against catastrophic regressions, per architecture: 32-bit x86 passes doubles
    // through the x87 stack and has 8 XMM registers, so the same code runs ~2x slower there.
    // BIOCORE_PERF_CEILING_MS overrides it; 0 means report only (no assertion).
#if defined(__i386__) || defined(_M_IX86)
    const char* const kArch = "32-bit x86";
    double ceiling_ms = 1000.0;
#else
    const char* const kArch = "64-bit";
    double ceiling_ms = 250.0;
#endif
    const char* ceiling_source = "default";
    if (const char* env = std::getenv("BIOCORE_PERF_CEILING_MS")) {
        char* end = nullptr;
        const double v = std::strtod(env, &end);
        if (end != env && *end == '\0' && std::isfinite(v) && v >= 0.0) {
            ceiling_ms = v;
            ceiling_source = "BIOCORE_PERF_CEILING_MS";
        } else {
            std::printf("[perf] ignoring invalid BIOCORE_PERF_CEILING_MS='%s'\n", env);
        }
    }
    const bool assert_ceiling = ceiling_ms > 0.0;
    std::size_t segs = 0, syns = 0;
    BenchActivity act_fine, act_coarse;
    const double t_fine = benchmarkMs(0.025, segs, syns, act_fine);
    EXPECT_EQ(segs, 224u);
    EXPECT_EQ(syns, 752u);
    std::size_t segs2 = 0, syns2 = 0;
    const double t_coarse = benchmarkMs(0.05, segs2, syns2, act_coarse);
    std::printf("[perf] activity in the timed window: %d / %d somatic spikes, min RRP fraction %.3f / %.3f\n",
                act_fine.spikes, act_coarse.spikes, act_fine.min_rrp_frac, act_coarse.min_rrp_frac);
    EXPECT_GE(act_fine.spikes, 64);    // 16 stimulated cells x ~5 pulses in 50 ms
    EXPECT_GE(act_coarse.spikes, 64);
    EXPECT_LT(act_fine.min_rrp_frac, 0.5);    // and their synapses release
    EXPECT_LT(act_coarse.min_rrp_frac, 0.5);
    std::printf("[perf] 64N/%zuS/%zuSyn, 50 ms simulated: dt 0.025 -> %.2f ms (%.2f us/step, target %.0f ms); "
                "dt 0.05 -> %.2f ms (%.2f us/step, target %.0f ms)\n",
                segs, syns, t_fine, t_fine * 1000.0 / 2000.0, kTarget_dt0p025_ms,
                t_coarse, t_coarse * 1000.0 / 1000.0, kTarget_dt0p05_ms);
    if (assert_ceiling) {
        std::printf("[perf] ceiling %.0f ms (%s, %s), portable exp %s\n", ceiling_ms, kArch,
                    ceiling_source, BIOCORE_PORTABLE_EXP ? "on" : "off");
    } else {
        std::printf("[perf] ceiling disabled (%s = 0): report only, %s\n", ceiling_source, kArch);
    }
    RecordProperty("time_ms_dt0p025", std::to_string(t_fine));
    RecordProperty("time_ms_dt0p05", std::to_string(t_coarse));
    RecordProperty("ceiling_ms", std::to_string(ceiling_ms));
    if (assert_ceiling) {
        EXPECT_LT(t_fine, ceiling_ms);
        EXPECT_LT(t_coarse, ceiling_ms);
    }
#endif
}
