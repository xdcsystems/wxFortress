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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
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
    e.run(20);
    const ModifierPoolCSR& m = e.modifiers();
    ASSERT_EQ(m.count, 4u);
    EXPECT_EQ(m.typeEnd(MOD_KV11) - m.typeBegin(MOD_KV11), 2u);
    for (uint32_t i = 0; i < 4; ++i) {
        EXPECT_GE(m.stateOf(i)[2], 0.0);
        EXPECT_EQ(m.stateOf(i)[1], m.type[i] == MOD_KV11 ? 21.0 : 20.0);
        if (i > 0) EXPECT_LE(m.type[i - 1], m.type[i]);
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
