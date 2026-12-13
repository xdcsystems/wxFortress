// BioCore - BioModifiers.cpp: the 48 Stage 1 mechanism kernels.
// Biophysics adapted, re-implemented and bug-fixed from the MindCopy BioNeuronCore
// reference (see THIRD_PARTY_NOTICES.md). All defects #1..#14 of the audit are fixed
// inside the equations below; each fix site carries a "Defect #N" comment.
//
// General rules
//   * Fast tier: gates advance with rushLarsen() over ctx.gate_dt_ms, currents are evaluated
//     at V^n and every ionic partial current is committed through ctx.addIonCurrent()
//     (outward-positive pA, tangent conductance nS >= 0; valence applied once inside
//     commitIonFlux). Non-ionic currents use ctx.addCurrent().
//   * Medium (0.5 ms) / slow (25 ms) tiers integrate with exact exponential relaxation, so
//     results are dt-invariant for piecewise-constant drives.
//   * Permeation uses GHK. The permeability of a channel is derived from a reference
//     conductance g_ref (nS) so that the GHK tangent conductance at the Nernst potential
//     of the BioUnits resting concentrations equals g_ref (Ca2+: the slope at 0 mV, as for
//     single-channel conductances measured in physiological Ca2+); the constants kInvT1[] below are
//     P*A (um^3/ms) per nS and were generated with BioMath ghkTangent_nS (CODATA2018, 37 C).
//     g_ref = density * area * gamma_pS * 1e-3 * open.
//   * Receptors are bound to a synapse: density = receptor count per synapse, the
//     synaptic weight scales the conductance.
//
// State slot conventions (8 doubles per modifier, set by initModifierState):
//   Nav16/12/11 : [0]=m [1]=h                    Kv11/Kv31 : [0]=n         Kv21 : [0]=n [1]=h
//   Kv42        : [0]=m [1]=h                    Kv7       : [0]=m [6]=PIP2 (defect #5)
//   SK          : [0]=activation                 BK        : [0]=m         KNa : [0]=activation
//   HCN2        : [0]=m                          Kir       : unused (instantaneous)
//   Cav1.3/L/2.1/3.1 : [0]=m [1]=h(VDI) [5]=h_CDI (defect #6)
//   Piezo2      : [0]=m [1]=stimulus 0..1 (written by the bridge) [2]=h
//   K2P/NALCN/Ca leak/CLC-2 : [0]=open scale (1.0)
//   Na/K pumps  : [5]=ouabain (nM, A3 only)       CA_BUFFER : [0]=bound Ca (mM) [1]=init flag
//   AMPA/GABAA  : [0]=r (open fraction)
//   NMDA/NMDA_2B: [0]=r [1]=last Mg block [4]=CDI coagonist state (defect #3)
//   Metabotropic receptors : [0]=occupancy/activation (read by the cascades)
//   CAMP_PKA    : [0]=cAMP (uM) [1]=PKA active fraction
//   PLC_IP3_DAG : [0]=IP3 (uM) [1]=DAG (uM) [2]=PLC activity
//   PKC         : [0]=active fraction
//   DARPP32     : [0]=p-Thr34 [1]=p-Thr75 [2]=PP1 activity [3]=effective PKA [4]=Cdk5 [5]=calcineurin
//   ECB_SYNTHESIS : [0]=eCB (uM)                 NB_CREB : [0]=pCREB fraction
//   CONNEXIN_CX36 : [0]=gate [1]=unit g (nS) [2]=gate last applied to the synaptic weights
#include "BioCore/BioModifiers.hpp"

#include <cmath>

namespace BioCore {
namespace {

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
// P*A (um^3/ms) per nS of reference conductance, indexed by IonType.
constexpr double kInvT1[kIonCount] = {
    0.00964414207428,   // Na
    0.0189213507318,    // K
    0.115408008527,     // Ca (reference slope taken at V = 0 mV: at E_Ca the GHK slope is ~0 for [Ca]i = 100 nM)
    0.0151254263841,    // Cl
    0.0999074618768,    // Mg
    0.0,                // A
    0.0};               // H

constexpr double kElemChargePerHz_pA = 1.602176634e-7;  // pA per (elementary charge / s)
constexpr double kAmountPerMolecule = 1.0 / 602214.076;  // mM*um^3 per single molecule (1e-18 mol = 602214 molecules)

// --- Pump constants (Na/K, King-Altman 4-state cycle) ---
constexpr double kNakK1 = 1.0, kNakK2 = 5.0, kNakK2m = 0.2, kNakK3 = 1.0, kNakK4 = 1.0;
constexpr double kNakDelta = 0.5;
constexpr double kNakZNet = 0.5;           // fraction of charge moved in the electrogenic step
constexpr double kNakKmNa_mM = 15.0;       // alpha1
constexpr double kNakKmNaA3_mM = 25.0;     // alpha3 (low Na affinity)
constexpr double kNakKmK_mM = 1.5;
constexpr double kNakKmAtp_mM = 0.1;
constexpr double kNakKcat_per_s = 150.0;
constexpr double kOuabainIc50_nM = 100.0;

constexpr double kPmcaKd_mM = 0.00025;
constexpr double kPmcaKcat_per_s = 100.0;
constexpr double kPmcaKmAtp_mM = 0.1;

constexpr double kNcxKcat_per_s = 2500.0;
constexpr double kKcc2Kcat_per_s = 50.0;
constexpr double kKcc2Ref_mM2 = kRestIntraK * kRestIntraCl;  // normalises the driving force

constexpr double kSercaKd_mM = 0.00027;
constexpr double kSercaKcat_per_s = 30.0;
constexpr double kErVolumeFraction = 0.1;      // ER volume / cytosolic volume
constexpr double kErCaRest_mM = 0.4;

constexpr double kBufferKd_mM = 0.0005;
constexpr double kBufferTau_ms = 0.3;

// Clamp helpers
inline double clamp01(double x) noexcept { return (std::min)((std::max)(x, 0.0), 1.0); }

// ---------------------------------------------------------------------------
// Gating helpers
// ---------------------------------------------------------------------------
struct Boltz { double vh; double k; };
struct BellTau { double vc; double w; double tmin; double tmax; };

// tau(V) = tmin + (tmax - tmin) / cosh((V - vc) / w); constant when tmin == tmax.
inline double tauBell(double V, const BellTau& b) noexcept {
    if (b.tmax == b.tmin) return b.tmin;
    const double e = bioExp((V - b.vc) / b.w);
    return b.tmin + (b.tmax - b.tmin) * 2.0 / (e + 1.0 / e);
}

inline double actInf(double V, const Boltz& b) noexcept { return boltzmannAct(V, b.vh, b.k); }
inline double inactInf(double V, const Boltz& b) noexcept { return boltzmannInact(V, b.vh, b.k); }

inline void relaxAct(double& x, double V, const Boltz& b, const BellTau& t, double dt) noexcept {
    x = rushLarsen(x, actInf(V, b), dt, tauBell(V, t));
}
inline void relaxInact(double& x, double V, const Boltz& b, const BellTau& t, double dt) noexcept {
    x = rushLarsen(x, inactInf(V, b), dt, tauBell(V, t));
}

// Gate with an optional per-engine lookup table (see GateTable). The table reproduces the
// exact Rush-Larsen update x += (x_inf - x) (1 - exp(-dt / tau)) with interpolated factors.
struct Gate {
    const GateTable* table = nullptr;
    Boltz b;
    BellTau t;
    bool inact = false;
    double dt = 0.0;

    void relax(double& x, double V) const noexcept {
        if (table != nullptr) {
            const double pos = (V - kGateTableVmin_mV) * (1.0 / kGateTableStep_mV);
            const double last = static_cast<double>(table->data.size() / 2 - 1);
            if (pos >= 0.0 && pos < last) {
                // pos is in [0, last): truncation equals floor without a libm call.
                const std::size_t ip = static_cast<std::size_t>(pos);
                const double f = pos - static_cast<double>(ip);
                const double* q = table->data.data() + 2 * ip;
                const double inf = q[0] + f * (q[2] - q[0]);
                const double decay = q[1] + f * (q[3] - q[1]);
                x += (inf - x) * decay;
                return;
            }
        }
        if (inact) relaxInact(x, V, b, t, dt);
        else relaxAct(x, V, b, t, dt);
    }
};

inline Gate makeGate(const KernelContext& c, const Boltz& b, const BellTau& t, bool inact) {
    Gate g;
    g.b = b;
    g.t = t;
    g.inact = inact;
    g.dt = c.gate_dt_ms;
    if (c.gates != nullptr) {
        const double key[6] = {b.vh, b.k, t.vc, t.w, t.tmin, t.tmax};
        const double dt = c.gate_dt_ms;
        g.table = c.gates->get(key, inact, dt, [&](GateTable& tab) {
            const auto n = static_cast<std::size_t>(
                std::llround((kGateTableVmax_mV - kGateTableVmin_mV) / kGateTableStep_mV)) + 1;
            tab.data.resize(2 * n);
            for (std::size_t i = 0; i < n; ++i) {
                const double V = kGateTableVmin_mV + kGateTableStep_mV * static_cast<double>(i);
                const double tau = tauBell(V, t);
                tab.data[2 * i] = inact ? inactInf(V, b) : actInf(V, b);
                // Same factor as rushLarsen(): 1 when tau is negligible against dt.
                tab.data[2 * i + 1] = (tau <= 1e-12 || dt >= 37.0 * tau) ? 1.0 : -bioExpm1(-dt / tau);
            }
        });
    }
    return g;
}

// ---------------------------------------------------------------------------
// Fused GHK partial current. Equivalent to ghkCurrent_pA + ghkTangent_nS (verified in the
// Stage 1 tests) but with one expm1 instead of four transcendental calls, using
// B(-u) = B(u) + u and B'(x) = (B - B^2) / x - B.
// pa is P * A * open in um^3/ms.
// ---------------------------------------------------------------------------
inline double ghkAddPA(KernelContext& c, uint32_t seg, int ion, double pa) noexcept {
    if (!(pa > 0.0)) return 0.0;
    const std::size_t ii = static_cast<std::size_t>(ion);
    const int z = kIonValence[ii];
    const double zF = static_cast<double>(z) * c.k.F;
    const double RT = c.k.R * c.k.T;
    const double ci = c.hot->intra(seg, ion);
    const double co = c.hot->extra(seg, ion);
    double Bp, Bm, dBp, dBm;
    if (c.ghk_cache != nullptr && z != 0 && (z == 1 || z == -1 || z == 2 || z == -2)) {
        // Cached per-segment exponential (computed once per fast step from V^n).
        const double* q = c.ghk_cache + seg * kGhkCacheStride + 4u * static_cast<std::size_t>((z < 0 ? -z : z) - 1);
        if (z > 0) {
            Bp = q[0]; Bm = q[1]; dBp = q[2]; dBm = q[3];
        } else {
            Bp = q[1]; Bm = q[0]; dBp = q[3]; dBm = q[2];
        }
    } else {
        const BernoulliPair bp = bernoulliPair(zF * (c.hot->V_m[seg] * 1e-3) / RT);
        Bp = bp.Bp;
        Bm = bp.Bm;
        dBp = bp.dBp;
        dBm = bp.dBm;
    }
    const double I = pa * kGhkToPa * zF * (ci * Bm - co * Bp);
    const double du = (zF * 1e-3) / RT;
    double G = pa * kGhkToPa * zF * du * (-ci * dBm - co * dBp);
    if (!(G > 0.0)) G = 0.0;
    c.addIonCurrent(seg, ion, I, G);
    return I;
}

// Reference conductance g_ref (nS) -> GHK partial current.
inline void ghkAddG(KernelContext& c, uint32_t seg, int ion, double g_ref_nS) noexcept {
    ghkAddPA(c, seg, ion, g_ref_nS * kInvT1[static_cast<std::size_t>(ion)]);
}

template <class Fn>
inline void forMods(KernelContext& c, uint32_t b, uint32_t e, Fn&& fn) {
    ModifierPoolCSR& m = *c.mods;
    for (uint32_t i = b; i < e; ++i) fn(i, m.segment[i], m.density[i], m.stateOf(i));
}

inline double chanG(const KernelContext& c, uint32_t seg, double density, double gamma_pS, double open) noexcept {
    return density * c.hot->area[seg] * gamma_pS * kPsToNs * open;
}

// Ligand concentration for a synaptic receptor (mM): bound cleft if the transmitter matches,
// else the segment volume-transmission pool when the receptor is unbound.
inline double ligandMM(const KernelContext& c, uint32_t mod, uint32_t seg, int nt) noexcept {
    const uint32_t s = c.mods->synapse[mod];
    if (s != kInvalidIndex && s < c.syn->count) {
        return static_cast<int>(c.syn->nt[s]) == nt ? c.syn->cleft_nt[s] : 0.0;
    }
    return (*c.cold)[seg].neurotransmitter[static_cast<std::size_t>(nt)];
}

// Volume-transmission + bound-cleft ligand for metabotropic receptors.
inline double ligandTotalMM(const KernelContext& c, uint32_t mod, uint32_t seg, int nt) noexcept {
    double L = (*c.cold)[seg].neurotransmitter[static_cast<std::size_t>(nt)];
    const uint32_t s = c.mods->synapse[mod];
    if (s != kInvalidIndex && s < c.syn->count && static_cast<int>(c.syn->nt[s]) == nt) L += c.syn->cleft_nt[s];
    return L;
}

inline double synWeight(const KernelContext& c, uint32_t mod) noexcept {
    const uint32_t s = c.mods->synapse[mod];
    return (s != kInvalidIndex && s < c.syn->count) ? c.syn->weight[s] : 1.0;
}

// ===========================================================================
// EXCITABILITY
// ===========================================================================
struct NavSpec { Boltz m; BellTau tm; Boltz h; BellTau th; double gamma_pS; };
//                          m act            tau_m                 h inact           tau_h
constexpr NavSpec kNav16{{-38.0, 6.0}, {-40.0, 20.0, 0.03, 0.15}, {-64.0, 6.0}, {-65.0, 25.0, 0.5, 8.0}, kGammaNav16_pS};
constexpr NavSpec kNav12{{-30.0, 6.5}, {-35.0, 20.0, 0.04, 0.18}, {-60.0, 6.0}, {-62.0, 25.0, 0.6, 9.0}, kGammaNav12_pS};
constexpr NavSpec kNav11{{-30.0, 6.0}, {-35.0, 20.0, 0.03, 0.15}, {-65.0, 6.0}, {-65.0, 25.0, 0.5, 8.0}, kGammaNav11_pS};

inline void navKernel(KernelContext& c, uint32_t b, uint32_t e, const NavSpec& sp) {
    const Gate gm = makeGate(c, sp.m, sp.tm, false);
    const Gate gh = makeGate(c, sp.h, sp.th, true);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double V = c.hot->V_m[seg];
        gm.relax(st[0], V);
        gh.relax(st[1], V);
        const double open = st[0] * st[0] * st[0] * st[1];
        ghkAddG(c, seg, ION_NA, chanG(c, seg, dens, sp.gamma_pS, open));
    });
}
void kNav16Fn(KernelContext& c, uint32_t b, uint32_t e) { navKernel(c, b, e, kNav16); }
void kNav12Fn(KernelContext& c, uint32_t b, uint32_t e) { navKernel(c, b, e, kNav12); }
void kNav11Fn(KernelContext& c, uint32_t b, uint32_t e) { navKernel(c, b, e, kNav11); }

// Potassium channels with an activation gate (power mpow) and an optional inactivation gate.
struct KvSpec {
    Boltz m; BellTau tm; int mpow;
    bool has_h; Boltz h; BellTau th;
    double gamma_pS;
};
constexpr KvSpec kKv11{{-30.0, 9.0}, {-40.0, 25.0, 1.5, 8.0}, 4, false, {0.0, 1.0}, {0.0, 1.0, 1.0, 1.0}, kGammaKv11_pS};
constexpr KvSpec kKv21{{5.0, 12.0}, {-10.0, 25.0, 6.0, 25.0}, 2, true, {-20.0, 8.0}, {0.0, 1.0, 1500.0, 1500.0}, kGammaKv21_pS};
constexpr KvSpec kKv31{{10.0, 9.0}, {0.0, 25.0, 0.5, 3.0}, 1, false, {0.0, 1.0}, {0.0, 1.0, 1.0, 1.0}, kGammaKv31_pS};
constexpr KvSpec kKv42{{-31.7, 9.0}, {-30.0, 25.0, 0.8, 3.0}, 3, true, {-47.4, 5.5}, {-50.0, 25.0, 12.0, 40.0}, kGammaKv42_pS};

inline double powInt(double x, int n) noexcept {
    switch (n) {
        case 1: return x;
        case 2: return x * x;
        case 3: return x * x * x;
        default: { const double x2 = x * x; return x2 * x2; }
    }
}

inline void kvKernel(KernelContext& c, uint32_t b, uint32_t e, const KvSpec& sp) {
    const Gate gm = makeGate(c, sp.m, sp.tm, false);
    const Gate gh = sp.has_h ? makeGate(c, sp.h, sp.th, true) : Gate{};
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double V = c.hot->V_m[seg];
        gm.relax(st[0], V);
        double open = powInt(st[0], sp.mpow);
        if (sp.has_h) {
            gh.relax(st[1], V);
            open *= st[1];
        }
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, sp.gamma_pS, open));
    });
}
void kKv11Fn(KernelContext& c, uint32_t b, uint32_t e) { kvKernel(c, b, e, kKv11); }
void kKv21Fn(KernelContext& c, uint32_t b, uint32_t e) { kvKernel(c, b, e, kKv21); }
void kKv31Fn(KernelContext& c, uint32_t b, uint32_t e) { kvKernel(c, b, e, kKv31); }
void kKv42Fn(KernelContext& c, uint32_t b, uint32_t e) { kvKernel(c, b, e, kKv42); }

// Kv7 / KCNQ M-current: open = m * PIP2 (defect #5: PIP2 starts at 1.0, not 0).
constexpr Boltz kKv7M{-40.0, 9.0};
constexpr BellTau kKv7Tau{-50.0, 30.0, 30.0, 100.0};
void kKv7Fn(KernelContext& c, uint32_t b, uint32_t e) {
    const Gate gm = makeGate(c, kKv7M, kKv7Tau, false);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double V = c.hot->V_m[seg];
        gm.relax(st[0], V);
        // Defect #5: PIP2 (state[6]) initialised to 1.0; channel open probability scales with it.
        const double pip2 = clamp01(st[Mech::KV7_STATE_PIP2]);
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, kGammaKv7_pS, st[0] * pip2));
    });
}
// Slow tier: PIP2 resynthesis vs PLC-driven depletion (exact relaxation, tau 4 s).
void kKv7SlowFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        double plc = 0.0;
        for (uint32_t k = c.hot->mod_begin[seg]; k < c.hot->mod_end[seg]; ++k) {
            const uint32_t j = c.mods->seg_index[k];
            if (c.mods->type[j] == MOD_PLC_IP3_DAG) plc = (std::max)(plc, c.mods->stateOf(j)[2]);
        }
        const double target = clamp01(1.0 - 0.9 * (std::max)(0.0, plc - 0.02) / 0.98);
        st[Mech::KV7_STATE_PIP2] = rushLarsen(st[Mech::KV7_STATE_PIP2], target, c.dt_ms, 4000.0);
    });
}

// SK: Hill(Ca; EC50 0.4 uM, n = 4), tau 20 ms. Defect #8/#9: flux through addIonCurrent.
constexpr double kSkEc50_mM = 0.0004;
inline double skTarget(double ca_mM) noexcept {
    const double r = ca_mM / kSkEc50_mM;
    const double r2 = r * r;
    const double r4 = r2 * r2;
    return r4 / (1.0 + r4);
}
void kSkFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double rl = rushLarsenFactor(c.gate_dt_ms, 20.0);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        st[0] = rushLarsenApply(st[0], skTarget((std::max)(0.0, c.hot->intra(seg, ION_CA))), rl);
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, kGammaSk_pS, st[0]));  // Defect #8/#9
    });
}

// BK: V1/2(Ca) = 110 - 36 ln(1 + Ca/0.5 uM) mV, slope 18 mV, tau 2 ms.
inline double bkVhalf(double ca_mM) noexcept { return 110.0 - 36.0 * std::log(1.0 + ca_mM / 0.0005); }
void kBkFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double rl = rushLarsenFactor(c.gate_dt_ms, 2.0);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double V = c.hot->V_m[seg];
        const double vh = bkVhalf((std::max)(0.0, c.hot->intra(seg, ION_CA)));
        st[0] = rushLarsenApply(st[0], boltzmannAct(V, vh, 18.0), rl);
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, kGammaBk_pS, st[0]));  // Defect #8/#9
    });
}

// Kir2.x: instantaneous rectification relative to E_K, sqrt([K]o) scaling.
void kKirFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double rtf = c.k.rtOverF_mV();
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double*) {
        const double V = c.hot->V_m[seg];
        const double ki = c.hot->intra(seg, ION_K);
        const double ko = c.hot->extra(seg, ION_K);
        if (!(ki > 0.0) || !(ko > 0.0)) return;
        const double EK = rtf * std::log(ko / ki);
        const double open = 1.0 / (1.0 + bioExp((V - EK + 10.0) / 12.0));
        const double scale = std::sqrt(ko / kRestExtraK);
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, kGammaKir_pS, open * scale));  // Defect #8/#9
    });
}

// KNa (KCNT1): Hill(Na_i; EC50 = 41 mM, n = 3.4) x weak voltage factor, tau 5 ms.
double knaTarget(double V, double na_mM) noexcept {
    if (!(na_mM > 0.0)) return 0.0;
    // Defect #1: EC50 = 41.0 mM (upstream used 0.041, saturating the channel at rest).
    const double r = std::pow(na_mM / Mech::KNA_NA_EC50_MM, Mech::KNA_HILL);
    return r / (1.0 + r) * boltzmannAct(V, -25.0, 40.0);
}
void kKnaFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double rl = rushLarsenFactor(c.gate_dt_ms, 5.0);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        st[0] = rushLarsenApply(st[0], knaTarget(c.hot->V_m[seg], c.hot->intra(seg, ION_NA)), rl);
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, kGammaKna_pS, st[0]));
    });
}

// HCN2: V1/2 -82, k 6; permeant to K (75% of g_ref) and Na (25%): E_rev about -30 mV.
constexpr Boltz kHcnM{-82.0, 6.0};   // m_inf = 1 / (1 + exp((V + 82) / 6))
constexpr BellTau kHcnTau{-90.0, 25.0, 100.0, 400.0};
void kHcn2Fn(KernelContext& c, uint32_t b, uint32_t e) {
    const Gate gm = makeGate(c, kHcnM, kHcnTau, true);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double V = c.hot->V_m[seg];
        gm.relax(st[0], V);
        const double g = chanG(c, seg, dens, kGammaHcn2_pS, st[0]);
        ghkAddG(c, seg, ION_K, 0.75 * g);
        ghkAddG(c, seg, ION_NA, 0.25 * g);
    });
}

// Calcium channels: open = m^2 h h_CDI. Defect #6: h_CDI (state[5]) initialised to 1.0 and
// relaxed towards 1 / (1 + Ca / Kd); the Ca2+ flux sign is handled by commitIonFlux.
struct CaSpec { Boltz m; BellTau tm; Boltz h; BellTau th; double gamma_pS; double cdi_kd_mM; };
constexpr CaSpec kCav13{{-38.0, 6.0}, {-40.0, 25.0, 2.0, 2.0}, {-52.0, 8.0}, {-60.0, 25.0, 100.0, 100.0}, kGammaCav13_pS, 0.003};
constexpr CaSpec kCaL  {{-20.0, 6.0}, {-30.0, 25.0, 1.5, 1.5}, {-40.0, 8.0}, {-60.0, 25.0, 120.0, 120.0}, kGammaCaL_pS, 0.0005};
constexpr CaSpec kCav21{{kCav21MVhalf_mV, kCav21MK_mV}, {0.0, 1.0, kCav21MTau_ms, kCav21MTau_ms},
                        {kCav21HVhalf_mV, kCav21HK_mV}, {0.0, 1.0, kCav21HTau_ms, kCav21HTau_ms},
                        kGammaCav21_pS, 0.002};
constexpr CaSpec kCav31{{-45.0, 5.5}, {-50.0, 20.0, 1.5, 6.0}, {-77.0, 5.0}, {-70.0, 20.0, 10.0, 60.0}, kGammaCav31_pS, 0.0};

inline void caKernel(KernelContext& c, uint32_t b, uint32_t e, const CaSpec& sp) {
    const double rl_cdi = rushLarsenFactor(c.gate_dt_ms, 20.0);
    const Gate gm = makeGate(c, sp.m, sp.tm, false);
    const Gate gh = makeGate(c, sp.h, sp.th, true);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double V = c.hot->V_m[seg];
        gm.relax(st[0], V);
        gh.relax(st[1], V);
        if (sp.cdi_kd_mM > 0.0) {
            const double ca = (std::max)(0.0, c.hot->intra(seg, ION_CA));
            double& cdi = st[Mech::CAL_STATE_HCDI];
            cdi = rushLarsenApply(cdi, 1.0 / (1.0 + ca / sp.cdi_kd_mM), rl_cdi);
        }
        const double cdi_f = sp.cdi_kd_mM > 0.0 ? st[Mech::CAL_STATE_HCDI] : 1.0;
        const double open = st[0] * st[0] * st[1] * cdi_f;
        ghkAddG(c, seg, ION_CA, chanG(c, seg, dens, sp.gamma_pS, open));
    });
}
void kCav13Fn(KernelContext& c, uint32_t b, uint32_t e) { caKernel(c, b, e, kCav13); }
void kCaLFn(KernelContext& c, uint32_t b, uint32_t e) { caKernel(c, b, e, kCaL); }
void kCav21Fn(KernelContext& c, uint32_t b, uint32_t e) { caKernel(c, b, e, kCav21); }
// Defect #8/#9: the T-type Ca2+ flux goes through addIonCurrent (inside ghkAddG).
void kCav31Fn(KernelContext& c, uint32_t b, uint32_t e) { caKernel(c, b, e, kCav31); }

// Piezo2: stimulus (state[1], 0..1 normalised indentation) -> m (tau 0.5 ms) with h inactivation.
// Non-selective cation channel: Na 50%, K 45%, Ca 5% of g_ref (reversal near 0 mV).
void kPiezo2Fn(KernelContext& c, uint32_t b, uint32_t e) {
    const double dt = c.gate_dt_ms;
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double stim = clamp01(st[1]);
        const double m_inf = boltzmannAct(stim, 0.5, 0.12);
        st[0] = rushLarsen(st[0], m_inf, dt, 0.5);
        const double h_inf = 1.0 - 0.85 * m_inf;
        st[2] = rushLarsen(st[2], h_inf, dt, h_inf < st[2] ? 5.0 : 50.0);
        const double g = chanG(c, seg, dens, kGammaPiezo2_pS, st[0] * st[2]);
        if (g > 0.0) {
            ghkAddG(c, seg, ION_NA, 0.50 * g);
            ghkAddG(c, seg, ION_K, 0.45 * g);
            ghkAddG(c, seg, ION_CA, 0.05 * g);
        }
    });
}

// ===========================================================================
// HOMEOSTASIS
// ===========================================================================
// K2P leak: K-selective background channel, state[0] = open scale.
void kK2pFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        ghkAddG(c, seg, ION_K, chanG(c, seg, dens, kGammaK2p_pS, st[0]));
    });
}

// NALCN: non-selective Na+/K+/Ca2+ leak (g_ref fractions 0.585 / 0.41 / 0.005).
// Defect #2: the total NALCN current is -(I_Na + I_K + I_Ca) in the inward-positive
// convention of the reference, i.e. every partial current enters the membrane equation with
// ONE consistent sign; upstream returned the K+ term with the inverted sign. Here all three
// partials are outward-positive GHK currents added through addIonCurrent.
void kNalcnFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double g = chanG(c, seg, dens, kGammaNalcn_pS, st[0]);
        ghkAddG(c, seg, ION_NA, 0.585 * g);
        ghkAddG(c, seg, ION_K, 0.41 * g);   // Defect #2: same sign convention as I_Na and I_Ca
        ghkAddG(c, seg, ION_CA, 0.005 * g);
    });
}

constexpr double kGammaCaLeak_pS = 1.0;
constexpr double kGammaClc2_pS = 2.5;
void kCaLeakFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        ghkAddG(c, seg, ION_CA, chanG(c, seg, dens, kGammaCaLeak_pS, st[0]));
    });
}
// CLC-2 type Cl- leak ("ionotropic Cl-"): GHK, state[0] = open scale. Defect #8/#9: via addIonCurrent.
void kIonoClFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        ghkAddG(c, seg, ION_CL, chanG(c, seg, dens, kGammaClc2_pS, st[0]));
    });
}

// Na/K pump normalised turnover in [0, 1) (King-Altman steady state of the 4-state Post-Albers
// cycle). Defect #12: the saturation terms a1 and a3 are guarded: if either is below 1e-12 the
// cycle stalls and the turnover is 0 (no division by zero / NaN at ATP depletion).
inline double nakTurnover(double V_mV, double na_i, double k_o, double atp, double km_na,
                          double rtf_mV) noexcept {
    const double na3 = na_i * na_i * na_i;
    const double km3 = km_na * km_na * km_na;
    const double f_na = na3 / (na3 + km3);
    const double k2 = k_o * k_o;
    const double f_k = k2 / (k2 + kNakKmK_mM * kNakKmK_mM);
    const double a_t = (std::max)(0.0, atp);
    const double f_atp = a_t / (a_t + kNakKmAtp_mM);
    const double a1 = kNakK1 * f_na * f_atp;
    const double a3 = kNakK3 * f_k;
    if (!(a1 >= Mech::PUMP_GUARD_EPS) || !(a3 >= Mech::PUMP_GUARD_EPS)) return 0.0;  // Defect #12
    const double eta = kNakZNet * V_mV / rtf_mV;
    // kNakDelta = 0.5: exp(-(1 - delta) eta) = 1 / exp(delta eta), one exponential.
    static_assert(kNakDelta == 0.5, "the reciprocal below assumes a symmetric barrier");
    const double ea = bioExp(kNakDelta * eta);
    const double a2 = kNakK2 * ea;
    const double b2 = kNakK2m / ea;
    const double denom = a3 / a1 + (b2 + a3) / a2 + 1.0 + a3 / kNakK4;
    const double vmax = kNakK3 / (kNakK3 / kNakK1 + 1.0 + kNakK3 / kNakK4);
    return (a3 / denom) / vmax;
}

inline void nakKernel(KernelContext& c, uint32_t b, uint32_t e, double km_na, bool ouabain) {
    const double rtf = c.k.rtOverF_mV();
    const double dt = c.dt_ms;
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        SegmentCold& cold = (*c.cold)[seg];
        double v = nakTurnover(c.hot->V_m[seg], c.hot->intra(seg, ION_NA), c.hot->extra(seg, ION_K),
                               cold.ATP_level, km_na, rtf);
        if (ouabain && st[5] > 0.0) v /= (1.0 + st[5] / kOuabainIc50_nM);
        if (!(v > 0.0)) return;
        // Cycle current q (pA): one elementary charge of net outward current per cycle.
        double q = dens * c.hot->area[seg] * kNakKcat_per_s * v * kElemChargePerHz_pA;
        // Limit the cycles of this step to the Na+ actually available (3 per cycle).
        const double vol = c.hot->vol[seg];
        const double na_amt = c.hot->intra(seg, ION_NA) * vol;
        const double cycles_amt = q * dt * kFcToAmountScale / c.k.F;   // mM*um^3
        if (3.0 * cycles_amt > 0.5 * na_amt) q *= 0.5 * na_amt / (3.0 * cycles_amt);
        // Stoichiometry 3 Na+ out / 2 K+ in => net +1 outward charge per cycle.
        c.addIonCurrent(seg, ION_NA, 3.0 * q, 0.0);
        c.addIonCurrent(seg, ION_K, -2.0 * q, 0.0);
        const double used = q * dt * kFcToAmountScale / c.k.F * kNakAtpPerCycle / vol;  // mM ATP
        cold.ATP_level = (std::max)(0.0, cold.ATP_level - used);
    });
}
void kNakFn(KernelContext& c, uint32_t b, uint32_t e) { nakKernel(c, b, e, kNakKmNa_mM, false); }
void kNakA3Fn(KernelContext& c, uint32_t b, uint32_t e) { nakKernel(c, b, e, kNakKmNaA3_mM, true); }

// PMCA: Ca2+ extrusion, 1 ATP per Ca2+ (defect #7), electrogenic (2 charges out per cycle).
void kPmcaFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double dt = c.dt_ms;
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double*) {
        SegmentCold& cold = (*c.cold)[seg];
        const double ca = (std::max)(0.0, c.hot->intra(seg, ION_CA));
        const double r = ca / kPmcaKd_mM;
        const double r2 = r * r;
        const double f_atp = cold.ATP_level / (cold.ATP_level + kPmcaKmAtp_mM);
        const double rate_hz = dens * c.hot->area[seg] * kPmcaKcat_per_s * r2 / (1.0 + r2) * f_atp;
        double I = rate_hz * 2.0 * kElemChargePerHz_pA;  // outward Ca2+ current (pA)
        const double vol = c.hot->vol[seg];
        const double n_ca = I * dt * kFcToAmountScale / (2.0 * c.k.F);  // mM*um^3 per step
        const double avail = 0.5 * ca * vol;
        if (n_ca > avail) I *= avail / n_ca;
        c.addIonCurrent(seg, ION_CA, I, 0.0);
        // Defect #7: one ATP per transported Ca2+ (upstream charged two).
        const double n_used = I * dt * kFcToAmountScale / (2.0 * c.k.F);
        cold.ATP_level = (std::max)(0.0, cold.ATP_level - Mech::PMCA_ATP_PER_CA * n_used / vol);
    });
}

// NCX, Shannon et al. 2004 (with saturation denominator). I_net > 0 is the reverse mode
// (3 Na+ out, 1 Ca2+ in, net +1 outward charge). Partial currents: Na +3 I, Ca -2 I.
void kNcxFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double rtf = c.k.rtOverF_mV();
    constexpr double kmnai3 = kNcxKmNai_mM * kNcxKmNai_mM * kNcxKmNai_mM;
    constexpr double kmnao3 = kNcxKmNao_mM * kNcxKmNao_mM * kNcxKmNao_mM;
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double*) {
        const double V = c.hot->V_m[seg];
        const double nai = c.hot->intra(seg, ION_NA);
        const double nao = c.hot->extra(seg, ION_NA);
        const double cao = c.hot->extra(seg, ION_CA);
        // Defect #11: Ca_i guarded (>= 1e-9 mM) so the activation/denominator terms are finite.
        const double cai = (std::max)(c.hot->intra(seg, ION_CA), Mech::NCX_CA_GUARD_MM);
        const double u = V / rtf;
        const double ex1 = bioExp(kNcxEta * u);
        // exp(-u) = B(u) / B(-u), reusing the per-segment GHK cache (z = +1) when present.
        const double* gq = c.ghk_cache != nullptr ? c.ghk_cache + seg * kGhkCacheStride : nullptr;
        const double emu = (gq != nullptr && gq[1] > 0.0) ? gq[0] / gq[1] : bioExp(-u);
        const double ex2 = ex1 * emu;                               // exp((eta - 1) u)
        const double nai3 = nai * nai * nai;
        const double nao3 = nao * nao * nao;
        const double kd = kNcxKdAct_mM / cai;
        const double ka = 1.0 / (1.0 + kd * kd);
        const double temp = ex1 * nai3 * cao - ex2 * nao3 * cai;
        // Defect #11: Shannon denominator including the saturation factor (1 + ksat ex2).
        const double den = (kNcxKmCai_mM * nao3 + kmnao3 * cai +
                            kmnai3 * cao * (1.0 + cai / kNcxKmCai_mM) + kNcxKmCao_mM * nai3 +
                            nai3 * cao + nao3 * cai) * (1.0 + kNcxKsat * ex2);
        const double I = dens * c.hot->area[seg] * kNcxKcat_per_s * kElemChargePerHz_pA * ka * temp / den;
        c.addIonCurrent(seg, ION_NA, 3.0 * I, 0.0);
        c.addIonCurrent(seg, ION_CA, -2.0 * I, 0.0);
    });
}

// KCC2: electroneutral K+/Cl- co-transport, flux proportional to ([K]i[Cl]i - [K]o[Cl]o).
// Defect #11: the flux is thermodynamically symmetric (it vanishes at the co-transport
// equilibrium and reverses below it). K+ out: I_K = +q; Cl- out: I_Cl = -q (z = -1).
void kKcc2Fn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double*) {
        const double drive = c.hot->intra(seg, ION_K) * c.hot->intra(seg, ION_CL) -
                             c.hot->extra(seg, ION_K) * c.hot->extra(seg, ION_CL);
        const double q = dens * c.hot->area[seg] * kKcc2Kcat_per_s * kElemChargePerHz_pA * drive / kKcc2Ref_mM2;
        c.addIonCurrent(seg, ION_K, q, 0.0);
        c.addIonCurrent(seg, ION_CL, -q, 0.0);
    });
}

// CA_BUFFER (medium tier): single-site buffer with total concentration `density` (mM),
// Kd 0.5 uM. state[0] = bound Ca (mM), state[1] = initialised flag. The free + bound total is
// conserved exactly; the bound pool relaxes towards the exact quadratic equilibrium.
void kCaBufferFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double decay = -bioExpm1(-c.dt_ms / kBufferTau_ms);
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double btot, double* st) {
        if (!(btot > 0.0)) return;
        double& ca = c.hot->intra(seg, ION_CA);
        if (ca < 0.0) ca = 0.0;
        if (st[1] < 0.5) {  // first use: equilibrate the bound pool with the present free Ca
            st[0] = btot * ca / (ca + kBufferKd_mM);
            st[1] = 1.0;
            return;
        }
        const double total = ca + st[0];
        // Solve bound = B (T - bound) / (Kd + T - bound):  bound^2 - (B + Kd + T) bound + B T = 0.
        const double s = btot + kBufferKd_mM + total;
        const double disc = (std::max)(0.0, s * s - 4.0 * btot * total);
        const double eq = 0.5 * (s - std::sqrt(disc));
        const double bound = st[0] + (eq - st[0]) * decay;
        st[0] = (std::min)((std::max)(bound, 0.0), total);
        ca = total - st[0];
    });
}

// SERCA (medium tier): cytosol -> ER store, 2 Ca2+ per ATP, Hill-2 in cytosolic Ca. The ER
// is an intracellular store with volume kErVolumeFraction * vol; moved Ca2+ amount is
// conserved: vol * Ca_i + kErVolumeFraction * vol * ER_Ca2 is constant under SERCA, leak and
// IP3-receptor release. The leak coefficient is chosen so that the rest state
// (Ca_i = 100 nM, ER 0.4 mM) is a fixed point.
constexpr double kSercaAmtPerCycle = kAmountPerMolecule * 2.0;   // mM*um^3 per pump cycle (2 Ca)
constexpr double kSercaRestHill = (kRestIntraCa / kSercaKd_mM) * (kRestIntraCa / kSercaKd_mM) /
                                  (1.0 + (kRestIntraCa / kSercaKd_mM) * (kRestIntraCa / kSercaKd_mM));
constexpr double kSercaLeakPerUnit = kSercaKcat_per_s * 1e-3 * kSercaAmtPerCycle * kSercaRestHill /
                                     (kErCaRest_mM - kRestIntraCa);      // (mM*um^3/ms)/mM per pump
constexpr double kIp3rGain = 20.0;
constexpr double kIp3rKd_uM = 0.5;
void kSercaFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double dt = c.dt_ms;
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double*) {
        SegmentCold& cold = (*c.cold)[seg];
        double& ca = c.hot->intra(seg, ION_CA);
        const double vol = c.hot->vol[seg];
        const double n_pumps = dens * c.hot->area[seg];
        const double r = ca / kSercaKd_mM;
        const double r2 = r * r;
        const double f_atp = cold.ATP_level / (cold.ATP_level + kPmcaKmAtp_mM);
        double n_up = n_pumps * kSercaKcat_per_s * 1e-3 * kSercaAmtPerCycle * (r2 / (1.0 + r2)) * f_atp * dt;
        double ip3 = 0.0;
        for (uint32_t k = c.hot->mod_begin[seg]; k < c.hot->mod_end[seg]; ++k) {
            const uint32_t j = c.mods->seg_index[k];
            if (c.mods->type[j] == MOD_PLC_IP3_DAG) ip3 = c.mods->stateOf(j)[0];
        }
        const double ip3_open = ip3 / (ip3 + kIp3rKd_uM);
        const double leak_coef = n_pumps * kSercaLeakPerUnit * (1.0 + kIp3rGain * ip3_open) * dt;
        double n_leak = leak_coef * (cold.ER_Ca2 - ca);
        // Positivity limits.
        const double ca_amt = ca * vol;
        const double er_vol = kErVolumeFraction * vol;
        const double er_amt = cold.ER_Ca2 * er_vol;
        if (n_up > 0.5 * ca_amt) n_up = 0.5 * ca_amt;
        if (n_leak > 0.5 * er_amt) n_leak = 0.5 * er_amt;
        if (n_leak < -0.5 * ca_amt) n_leak = -0.5 * ca_amt;
        const double net = n_up - n_leak;   // into the ER
        ca -= net / vol;
        cold.ER_Ca2 += net / er_vol;
        cold.ATP_level = (std::max)(0.0, cold.ATP_level - 0.5 * n_up / vol);  // 1 ATP per 2 Ca2+
    });
}

// NB_SOMA_ATP (medium tier): ATP synthesis, dATP/dt = k (5 - ATP), k = density (1/s).
// The explicit consumption by pumps (fast tier) is subtracted elsewhere; the engine clamps
// ATP to [0, 5] mM. Defect #12: ATP bounded in [0, 5] mM.
void kAtpFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double k_per_s, double*) {
        SegmentCold& cold = (*c.cold)[seg];
        const double decay = bioExp(-k_per_s * 1e-3 * c.dt_ms);
        double a = kAtpMax_mM + (cold.ATP_level - kAtpMax_mM) * decay;
        cold.ATP_level = clampValue(a, kAtpMin_mM, kAtpMax_mM);
    });
}

// ===========================================================================
// SIGNALLING: ionotropic receptors
// ===========================================================================
// Two-state binding scheme dr/dt = a L (1 - r) - b r, integrated exactly for constant L.
struct RecSpec { double alpha_per_mM_ms; double beta_per_ms; double gamma_pS; int nt; };
constexpr RecSpec kAmpaSpec{1.1, 0.19, kGammaAmpa_pS, NT_GLUTAMATE};
constexpr RecSpec kNmdaSpec{0.072, 0.0066, kGammaNmda_pS, NT_GLUTAMATE};
constexpr RecSpec kNmda2bSpec{0.072, 0.0035, kGammaNmda_pS, NT_GLUTAMATE};
constexpr RecSpec kGabaaSpec{5.0, 0.18, kGammaGabaa_pS, NT_GABA};

constexpr double kNmdaPCaRatio = 3.6;     // P_Ca / P_monovalent
constexpr double kNmdaMg2bScale = 0.8;    // GluN2B: slightly weaker Mg2+ block (scale on [Mg]o)
constexpr double kHco3Fraction = 0.2;     // g_HCO3 / g_Cl of GABA-A
constexpr double kHco3Erev_mV = -12.0;

inline double updateR(double r, double L, const RecSpec& sp, double dt) noexcept {
    const double ab = sp.alpha_per_mM_ms * L;
    const double rate = ab + sp.beta_per_ms;
    const double rinf = ab / rate;
    return rinf + (r - rinf) * bioExp(-rate * dt);
}

// AMPA: Na+ and K+ (equal permeability), Ca2+-impermeable. Defect #14: never touches spine_ICa_accum.
void kAmpaFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double decay_beta = bioExp(-kAmpaSpec.beta_per_ms * c.dt_ms);   // updateR() at L = 0
    forMods(c, b, e, [&](uint32_t i, uint32_t seg, double dens, double* st) {
        const double L = ligandMM(c, i, seg, kAmpaSpec.nt);
        if (L <= 0.0 && st[0] < 1e-12) { st[0] = 0.0; return; }
        st[0] = L == 0.0 ? st[0] * decay_beta : updateR(st[0], L, kAmpaSpec, c.dt_ms);
        const double g = dens * kAmpaSpec.gamma_pS * kPsToNs * synWeight(c, i) * st[0];
        const double pa = g * kInvT1[ION_K];
        ghkAddPA(c, seg, ION_NA, pa);
        ghkAddPA(c, seg, ION_K, pa);
    });
}

inline void nmdaKernel(KernelContext& c, uint32_t b, uint32_t e, const RecSpec& sp, double mg_scale) {
    forMods(c, b, e, [&](uint32_t i, uint32_t seg, double dens, double* st) {
        const double L = ligandMM(c, i, seg, sp.nt);
        if (L <= 0.0 && st[0] < 1e-12) { st[0] = 0.0; return; }
        st[0] = updateR(st[0], L, sp, c.dt_ms);
        // Defect #3: Mg2+ block from the live extracellular [Mg2+] (not a constant), and the
        // CDI coagonist state (init 1.0): both factors are applied before ANY partial current
        // (Na, K and Ca) is committed.
        const double mg = nmdaMgBlock(c.hot->V_m[seg], mg_scale * c.hot->extra(seg, ION_MG));
        st[1] = mg;
        const double cdi = clamp01(st[Mech::NMDA_STATE_CDI]);
        const double g = dens * sp.gamma_pS * kPsToNs * synWeight(c, i) * st[0] * mg * cdi;
        if (!(g > 0.0)) return;
        const double pa = g * kInvT1[ION_K];
        ghkAddPA(c, seg, ION_NA, pa);
        ghkAddPA(c, seg, ION_K, pa);
        // Ca2+ partial current; Defect #14: spine Ca only from this real Ca2+ current.
        const double i_ca = ghkAddPA(c, seg, ION_CA, kNmdaPCaRatio * pa);
        const uint32_t s = c.mods->synapse[i];
        if (s != kInvalidIndex && s < c.syn->count) c.syn->spine_ICa_accum[s] += i_ca * c.dt_ms;
    });
}
void kNmdaFn(KernelContext& c, uint32_t b, uint32_t e) { nmdaKernel(c, b, e, kNmdaSpec, 1.0); }
void kNmda2bFn(KernelContext& c, uint32_t b, uint32_t e) { nmdaKernel(c, b, e, kNmda2bSpec, kNmdaMg2bScale); }

// NMDA CDI coagonist state (slow tier): driven by the spine Ca2+ of the bound synapse.
void kNmdaSlowFn(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t i, uint32_t seg, double, double* st) {
        const uint32_t s = c.mods->synapse[i];
        const double ca = (s != kInvalidIndex && s < c.syn->count) ? c.syn->spine_Ca[s]
                                                                    : c.hot->intra(seg, ION_CA);
        const double target = 1.0 / (1.0 + (std::max)(0.0, ca) / 0.005);
        double& cdi = st[Mech::NMDA_STATE_CDI];
        cdi = rushLarsen(cdi, target, c.dt_ms, 300.0);
    });
}

// GABA-A: Cl- through GHK (ion pool moves) plus a HCO3- ohmic component (HCO3- is not a
// tracked ion). Never touches spine_ICa_accum (defect #14).
void kGabaaFn(KernelContext& c, uint32_t b, uint32_t e) {
    const double decay_beta = bioExp(-kGabaaSpec.beta_per_ms * c.dt_ms);  // updateR() at L = 0
    forMods(c, b, e, [&](uint32_t i, uint32_t seg, double dens, double* st) {
        const double L = ligandMM(c, i, seg, kGabaaSpec.nt);
        if (L <= 0.0 && st[0] < 1e-12) { st[0] = 0.0; return; }
        st[0] = L == 0.0 ? st[0] * decay_beta : updateR(st[0], L, kGabaaSpec, c.dt_ms);
        const double g = dens * kGabaaSpec.gamma_pS * kPsToNs * synWeight(c, i) * st[0];
        if (!(g > 0.0)) return;
        ghkAddG(c, seg, ION_CL, g);
        const double gh = kHco3Fraction * g;
        c.addCurrent(seg, gh * (c.hot->V_m[seg] - kHco3Erev_mV), gh);
    });
}

// ===========================================================================
// SIGNALLING: metabotropic receptors (slow tier: activation) + GIRK coupling (fast tier)
// ===========================================================================
struct MetabSpec { int nt; double kd_mM; double tau_ms; };
constexpr MetabSpec kD1Spec{NT_DOPAMINE, 0.001, 500.0};
constexpr MetabSpec kD2Spec{NT_DOPAMINE, 0.0001, 500.0};
constexpr MetabSpec k5ht1aSpec{NT_SEROTONIN, 0.0001, 500.0};
constexpr MetabSpec k5ht2aSpec{NT_SEROTONIN, 0.001, 500.0};
constexpr MetabSpec kA2aSpec{NT_ADENOSINE, 0.0005, 500.0};
constexpr MetabSpec kMglur5Spec{NT_GLUTAMATE, 0.01, 300.0};
constexpr MetabSpec kCb1Spec{NT_ENDOCANNABINOID, 0.0003, 500.0};

inline void metabSlow(KernelContext& c, uint32_t b, uint32_t e, const MetabSpec& sp) {
    const double decay = -bioExpm1(-c.dt_ms / sp.tau_ms);
    forMods(c, b, e, [&](uint32_t i, uint32_t seg, double, double* st) {
        const double L = ligandTotalMM(c, i, seg, sp.nt);
        const double inf = L > 0.0 ? L / (L + sp.kd_mM) : 0.0;
        st[0] += (inf - st[0]) * decay;
    });
}
void kD1Slow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, kD1Spec); }
void kD2Slow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, kD2Spec); }
void k5ht1aSlow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, k5ht1aSpec); }
void k5ht2aSlow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, k5ht2aSpec); }
void kA2aSlow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, kA2aSpec); }
void kMglur5Slow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, kMglur5Spec); }
void kCb1Slow(KernelContext& c, uint32_t b, uint32_t e) { metabSlow(c, b, e, kCb1Spec); }

// Gi/o -> GIRK K+ current (defect #8/#9: through addIonCurrent). density = coupling scale.
constexpr double kGirkG_nS_per_um2 = 2.0e-5;
inline void girkFast(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double dens, double* st) {
        const double a = st[0];
        if (a < 1e-6) return;
        const double open = a * a / (a * a + 0.25 * 0.25);   // cooperative G-protein gating
        ghkAddG(c, seg, ION_K, dens * c.hot->area[seg] * kGirkG_nS_per_um2 * open);
    });
}
void kD2Fast(KernelContext& c, uint32_t b, uint32_t e) { girkFast(c, b, e); }
void k5ht1aFast(KernelContext& c, uint32_t b, uint32_t e) { girkFast(c, b, e); }

// Receptor/cascade signal scan over the modifiers of one segment.
struct SegSignals {
    double gs = 0.0, gi = 0.0, gq = 0.0;
    double pka = 0.0, dag = 0.0, ip3 = 0.0, plc = 0.0;
};
inline SegSignals scanSegment(const KernelContext& c, uint32_t seg) noexcept {
    SegSignals r;
    for (uint32_t k = c.hot->mod_begin[seg]; k < c.hot->mod_end[seg]; ++k) {
        const uint32_t j = c.mods->seg_index[k];
        const double* s = c.mods->stateOf(j);
        switch (c.mods->type[j]) {
            case MOD_NT_RECEPTOR_D1:
            case MOD_NT_RECEPTOR_A2A: r.gs += s[0]; break;
            case MOD_NT_RECEPTOR_D2:
            case MOD_NT_RECEPTOR_5HT1A:
            case MOD_NT_RECEPTOR_CB1: r.gi += s[0]; break;
            case MOD_NT_RECEPTOR_5HT2A:
            case MOD_NT_RECEPTOR_MGLUR5: r.gq += s[0]; break;
            case MOD_CAMP_PKA: r.pka = s[1]; break;
            case MOD_PLC_IP3_DAG: r.ip3 = s[0]; r.dag = s[1]; r.plc = s[2]; break;
            default: break;
        }
    }
    r.gs = (std::min)(r.gs, 1.0);
    r.gi = (std::min)(r.gi, 1.0);
    r.gq = (std::min)(r.gq, 1.0);
    return r;
}

// cAMP / PKA: dcAMP/dt = k_ac (1 + 8 Gs)(1 - 0.7 Gi) - k_pde cAMP; PKA = Hill-2(cAMP; 0.3 uM).
constexpr double kCampRest_uM = 0.1;
constexpr double kPdeTau_ms = 1500.0;
constexpr double kPkaKd_uM = 0.3;
inline double pkaOf(double camp_uM) noexcept {
    const double a = camp_uM * camp_uM;
    return a / (a + kPkaKd_uM * kPkaKd_uM);
}
void kCampPkaSlow(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const SegSignals sg = scanSegment(c, seg);
        const double ss = kCampRest_uM * (1.0 + 8.0 * sg.gs) * (1.0 - 0.7 * sg.gi);
        st[0] = ss + (st[0] - ss) * expDecay(c.dt_ms, kPdeTau_ms);
        st[1] = rushLarsen(st[1], pkaOf(st[0]), c.dt_ms, 500.0);
    });
}

// PLC / IP3 / DAG: Gq-driven; IP3 max 2 uM, DAG max 5 uM at full PLC activity.
void kPlcSlow(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const SegSignals sg = scanSegment(c, seg);
        const double plc = clamp01(0.02 + sg.gq);
        st[2] = rushLarsen(st[2], plc, c.dt_ms, 300.0);
        st[0] = rushLarsen(st[0], 2.0 * st[2], c.dt_ms, 1000.0);
        st[1] = rushLarsen(st[1], 5.0 * st[2], c.dt_ms, 2000.0);
    });
}

// PKC: DAG (Kd 1 uM) x Ca (Kd 0.5 uM) coincidence detector.
void kPkcSlow(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const SegSignals sg = scanSegment(c, seg);
        const double ca_uM = (std::max)(0.0, c.hot->intra(seg, ION_CA)) * kMmToUm;
        const double target = sg.dag / (sg.dag + 1.0) * ca_uM / (ca_uM + 0.5);
        st[0] = rushLarsen(st[0], target, c.dt_ms, 1000.0);
    });
}

// DARPP-32. Defect #10: Thr34 (PKA-driven, inhibits PP1; dephosphorylated by active
// calcineurin) and Thr75 (Cdk5-driven, inhibits PKA) are SEPARATE ODEs; PKA acting on Thr34
// is the Thr75-attenuated PKA. dx/dt = a (1 - x) - b x integrated exactly.
constexpr double kDarppK34 = 6.0e-4, kDarppKbase34 = 2.0e-4, kDarppKcn = 4.0e-3;
constexpr double kDarppK75 = 4.0e-4, kDarppKpp2a = 2.0e-4;
inline double linearRelax(double x, double a, double bk, double dt) noexcept {
    const double rate = a + bk;
    if (!(rate > 0.0)) return x;
    const double xs = a / rate;
    return xs + (x - xs) * bioExp(-rate * dt);
}
void kDarpp32Slow(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const SegSignals sg = scanSegment(c, seg);
        const double ca_uM = (std::max)(0.0, c.hot->intra(seg, ION_CA)) * kMmToUm;
        const double r = ca_uM / 0.5;
        const double can = (r * r) / (1.0 + r * r);                  // calcineurin activity
        st[5] = can;
        // Thr75 (Cdk5) -> inhibits PKA.
        st[1] = linearRelax(st[1], kDarppK75 * st[4], kDarppKpp2a, c.dt_ms);
        const double pka_eff = sg.pka * (1.0 - 0.7 * st[1]);
        st[3] = pka_eff;
        // Thr34 (PKA) -> inhibits PP1; calcineurin dephosphorylates p-Thr34.
        st[0] = linearRelax(st[0], kDarppK34 * pka_eff, kDarppKbase34 + kDarppKcn * can, c.dt_ms);
        st[2] = 1.0 - 0.9 * st[0];                                    // PP1 activity
    });
}

// eCB synthesis (2-AG): DAG x Ca coincidence, dE/dt = S - E/tau.
// Defect #13: decay uses the exact factor exp(-dt / tau), never a fixed *0.9 per tick.
constexpr double kEcbSynth_per_ms = 1.0e-3;
void kEcbSlow(KernelContext& c, uint32_t b, uint32_t e) {
    const double decay = bioExp(-c.dt_ms / Mech::ECB_TAU_MS);   // Defect #13
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const SegSignals sg = scanSegment(c, seg);
        const double ca = (std::max)(0.0, c.hot->intra(seg, ION_CA));
        const double synth = kEcbSynth_per_ms * sg.dag * ca / (ca + 0.0005);   // uM/ms
        st[0] = st[0] * decay + synth * Mech::ECB_TAU_MS * (1.0 - decay);
        (*c.cold)[seg].neurotransmitter[NT_ENDOCANNABINOID] = st[0] * kUmToMm;
    });
}

// CREB (CaMKIV/PKA -> pCREB). Defect #4: Ca Kd = 0.5 uM (0.0005 mM), not 0.5 mM.
constexpr double kCrebKphos = 2.0e-4, kCrebKdephos = 2.0e-4;
void kCrebSlow(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const SegSignals sg = scanSegment(c, seg);
        const double ca = (std::max)(0.0, c.hot->intra(seg, ION_CA));
        const double act = ca / (ca + Mech::CREB_CA_KD_MM) * (1.0 + sg.pka) * 0.5;
        st[0] = linearRelax(st[0], kCrebKphos * act, kCrebKdephos, c.dt_ms);
        (*c.cold)[seg].transcription_signal = st[0];
    });
}

// Cx36 (slow tier): Ca2+/CaM gating of the electrical-synapse coupling. No Vj gating.
// The gap current itself is applied by the engine as g_gap * weight * (Va - Vb); this
// kernel only rescales weight by the ratio new/old of the pre*post gate product.
void kCx36Slow(KernelContext& c, uint32_t b, uint32_t e) {
    forMods(c, b, e, [&](uint32_t, uint32_t seg, double, double* st) {
        const double ca_uM = (std::max)(0.0, c.hot->intra(seg, ION_CA)) * kMmToUm;
        const double r = ca_uM / 2.0;
        st[0] = rushLarsen(st[0], 1.0 / (1.0 + r * r), c.dt_ms, 2000.0);
    });
    if (c.syn->count == 0) return;
    auto gateOf = [&](uint32_t seg) -> double {
        double g = 1.0;
        for (uint32_t k = c.hot->mod_begin[seg]; k < c.hot->mod_end[seg]; ++k) {
            const uint32_t j = c.mods->seg_index[k];
            if (c.mods->type[j] == MOD_CONNEXIN_CX36) g = c.mods->stateOf(j)[0];
        }
        return g;
    };
    auto prevOf = [&](uint32_t seg) -> double {
        double g = 1.0;
        for (uint32_t k = c.hot->mod_begin[seg]; k < c.hot->mod_end[seg]; ++k) {
            const uint32_t j = c.mods->seg_index[k];
            if (c.mods->type[j] == MOD_CONNEXIN_CX36) g = c.mods->stateOf(j)[2];
        }
        return g;
    };
    for (std::size_t s = 0; s < c.syn->count; ++s) {
        if (c.syn->type[s] != SYNAPSE_TYPE_ELECTRICAL) continue;
        const uint32_t a = c.syn->pre_seg[s];
        const uint32_t bb = c.syn->post_seg[s];
        const double now = gateOf(a) * gateOf(bb);
        const double old = (std::max)(1e-3, prevOf(a) * prevOf(bb));
        if (now != old) c.syn->weight[s] *= (std::max)(1e-3, now) / old;
    }
    forMods(c, b, e, [&](uint32_t, uint32_t, double, double* st) { st[2] = st[0]; });
}

// ===========================================================================
// Initial state
// ===========================================================================
constexpr double kInitV_mV = -70.0;

} // namespace

void initModifierState(uint8_t type, double* state) noexcept {
    for (int i = 0; i < kMaxStateVars; ++i) state[i] = 0.0;
    const double V = kInitV_mV;
    auto navInit = [&](const NavSpec& sp) {
        state[0] = actInf(V, sp.m);
        state[1] = inactInf(V, sp.h);
    };
    auto kvInit = [&](const KvSpec& sp) {
        state[0] = actInf(V, sp.m);
        state[1] = sp.has_h ? inactInf(V, sp.h) : 1.0;
    };
    auto caInit = [&](const CaSpec& sp) {
        state[0] = actInf(V, sp.m);
        state[1] = inactInf(V, sp.h);
        state[Mech::CAL_STATE_HCDI] = Mech::CAL_HCDI_INIT;   // Defect #6
    };
    switch (type) {
        case MOD_AXON_NAV16: navInit(kNav16); break;
        case MOD_AXON_NAV12: navInit(kNav12); break;
        case MOD_NAV11: navInit(kNav11); break;
        case MOD_KV11: kvInit(kKv11); break;
        case MOD_KV21: kvInit(kKv21); break;
        case MOD_KV31: kvInit(kKv31); break;
        case MOD_KV42: kvInit(kKv42); break;
        case MOD_KV7_MCURRENT:
            state[0] = actInf(V, kKv7M);
            state[Mech::KV7_STATE_PIP2] = Mech::KV7_PIP2_INIT;   // Defect #5
            break;
        case MOD_SK_CHANNEL: state[0] = skTarget(kRestIntraCa); break;
        case MOD_BK_CHANNEL: state[0] = boltzmannAct(V, bkVhalf(kRestIntraCa), 18.0); break;
        case MOD_KNA_KCNT1: state[0] = knaTarget(V, kRestIntraNa); break;
        case MOD_HCN2: state[0] = boltzmannInact(V, kHcnM.vh, kHcnM.k); break;
        case MOD_CAV13: caInit(kCav13); break;
        case MOD_CA_L_TYPE: caInit(kCaL); break;
        case MOD_CAV21: caInit(kCav21); break;
        case MOD_CAV31: caInit(kCav31); break;
        case MOD_PIEZO2: state[2] = 1.0; break;
        case MOD_K2P_LEAK:
        case MOD_NALCN:
        case MOD_CA_LEAK:
        case MOD_IONOTROPIC_CL: state[0] = 1.0; break;
        case MOD_NT_RECEPTOR_NMDA:
        case MOD_NT_RECEPTOR_NMDA_2B:
            state[1] = nmdaMgBlock(V, kRestExtraMg);
            state[Mech::NMDA_STATE_CDI] = Mech::NMDA_CDI_COAGONIST_INIT;   // Defect #3
            break;
        case MOD_CAMP_PKA:
            state[0] = kCampRest_uM;
            state[1] = pkaOf(kCampRest_uM);
            break;
        case MOD_PLC_IP3_DAG:
            state[0] = 0.04;
            state[1] = 0.1;
            state[2] = 0.02;
            break;
        case MOD_PKC: state[0] = 0.015; break;
        case MOD_PP1_INHIBITOR_DARPP32:
            state[0] = 0.1;
            state[1] = 0.5;
            state[2] = 0.91;
            state[3] = 0.065;
            state[4] = 0.5;
            state[5] = 0.04;
            break;
        case MOD_ECB_SYNTHESIS: state[0] = 0.004; break;
        case MOD_NB_CREB_TRANSCRIPTION: state[0] = 0.02; break;
        case MOD_CONNEXIN_CX36:
            state[0] = 1.0;
            state[1] = Mech::CX36_UNIT_G_NS;
            state[2] = 1.0;
            break;
        default: break;   // pumps, buffers, receptors (r = 0): all-zero state is the rest state
    }
}

ModifierKernelTable makeStage1KernelTable() {
    ModifierKernelTable t;
    // Fast tier
    t.fast[MOD_AXON_NAV16] = &kNav16Fn;
    t.fast[MOD_AXON_NAV12] = &kNav12Fn;
    t.fast[MOD_NAV11] = &kNav11Fn;
    t.fast[MOD_KV11] = &kKv11Fn;
    t.fast[MOD_KV21] = &kKv21Fn;
    t.fast[MOD_KV31] = &kKv31Fn;
    t.fast[MOD_KV42] = &kKv42Fn;
    t.fast[MOD_KV7_MCURRENT] = &kKv7Fn;
    t.fast[MOD_SK_CHANNEL] = &kSkFn;
    t.fast[MOD_BK_CHANNEL] = &kBkFn;
    t.fast[MOD_KIR_CHANNEL] = &kKirFn;
    t.fast[MOD_KNA_KCNT1] = &kKnaFn;
    t.fast[MOD_HCN2] = &kHcn2Fn;
    t.fast[MOD_CAV13] = &kCav13Fn;
    t.fast[MOD_CA_L_TYPE] = &kCaLFn;
    t.fast[MOD_CAV21] = &kCav21Fn;
    t.fast[MOD_CAV31] = &kCav31Fn;
    t.fast[MOD_PIEZO2] = &kPiezo2Fn;
    t.fast[MOD_K2P_LEAK] = &kK2pFn;
    t.fast[MOD_NALCN] = &kNalcnFn;
    t.fast[MOD_CA_LEAK] = &kCaLeakFn;
    t.fast[MOD_IONOTROPIC_CL] = &kIonoClFn;
    t.fast[MOD_PUMP_NAK] = &kNakFn;
    t.fast[MOD_PUMP_NAK_A3] = &kNakA3Fn;
    t.fast[MOD_PMCA] = &kPmcaFn;
    t.fast[MOD_NCX] = &kNcxFn;
    t.fast[MOD_KCC2] = &kKcc2Fn;
    t.fast[MOD_NT_RECEPTOR_AMPA] = &kAmpaFn;
    t.fast[MOD_NT_RECEPTOR_NMDA] = &kNmdaFn;
    t.fast[MOD_NT_RECEPTOR_NMDA_2B] = &kNmda2bFn;
    t.fast[MOD_NT_RECEPTOR_GABAA] = &kGabaaFn;
    t.fast[MOD_NT_RECEPTOR_D2] = &kD2Fast;
    t.fast[MOD_NT_RECEPTOR_5HT1A] = &k5ht1aFast;
    // Medium tier
    t.medium[MOD_CA_BUFFER] = &kCaBufferFn;
    t.medium[MOD_SERCA] = &kSercaFn;
    t.medium[MOD_NB_SOMA_ATP] = &kAtpFn;
    // Slow tier
    t.slow[MOD_KV7_MCURRENT] = &kKv7SlowFn;
    t.slow[MOD_NT_RECEPTOR_NMDA] = &kNmdaSlowFn;
    t.slow[MOD_NT_RECEPTOR_NMDA_2B] = &kNmdaSlowFn;
    t.slow[MOD_NT_RECEPTOR_D1] = &kD1Slow;
    t.slow[MOD_NT_RECEPTOR_D2] = &kD2Slow;
    t.slow[MOD_NT_RECEPTOR_5HT1A] = &k5ht1aSlow;
    t.slow[MOD_NT_RECEPTOR_5HT2A] = &k5ht2aSlow;
    t.slow[MOD_NT_RECEPTOR_A2A] = &kA2aSlow;
    t.slow[MOD_NT_RECEPTOR_MGLUR5] = &kMglur5Slow;
    t.slow[MOD_NT_RECEPTOR_CB1] = &kCb1Slow;
    t.slow[MOD_CAMP_PKA] = &kCampPkaSlow;
    t.slow[MOD_PLC_IP3_DAG] = &kPlcSlow;
    t.slow[MOD_PKC] = &kPkcSlow;
    t.slow[MOD_PP1_INHIBITOR_DARPP32] = &kDarpp32Slow;
    t.slow[MOD_ECB_SYNTHESIS] = &kEcbSlow;
    t.slow[MOD_NB_CREB_TRANSCRIPTION] = &kCrebSlow;
    t.slow[MOD_CONNEXIN_CX36] = &kCx36Slow;
    return t;
}

} // namespace BioCore
