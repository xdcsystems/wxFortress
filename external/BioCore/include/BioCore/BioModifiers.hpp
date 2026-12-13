// BioCore - BioModifiers.hpp: kernel interface for the Stage 1 mechanism set.
//
// Mechanisms are evaluated as grouped-by-type kernels: the engine calls one function per
// ModType over the contiguous range [begin, end) of ModifierPoolCSR (all modifiers of that
// type, sorted by segment). Kernels are plain function pointers held in a per-engine
// ModifierKernelTable (no global mutable state, fully re-entrant).
//
// Fast-tier contract:
//   * gates are advanced with rushLarsen() over ctx.gate_dt_ms (half step on the first
//     step, staggered to t^{n+1/2} afterwards);
//   * membrane currents are evaluated at V^n and accumulated with ctx.addCurrent() /
//     ctx.addIonCurrent() (outward positive pA, tangent conductance nS >= 0);
//   * every transmembrane ion flux goes through ctx.addIonCurrent() -> commitIonFlux(),
//     which conserves vol * c_in + vol_extra * c_out exactly and applies the valence once;
//   * a kernel that switches a conductance abruptly calls ctx.flagDiscontinuity() so the
//     engine applies Rannacher smoothing on that step.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "BioCore/BioMath.hpp"
#include "BioCore/BioSolvers.hpp"
#include "BioCore/BioTypes.hpp"

namespace BioCore {

enum class Tier : uint8_t {
    Fast = 0,    // dt_fast (0.025 or 0.05 ms): gating, currents, active synapses
    Medium = 1,  // 0.5 ms: RRP refill, spine Ca, homeostasis
    Slow = 2     // 25 ms: second messengers, kinases, transcription, plasticity
};

// Voltage lookup table for one Rush-Larsen gate (Boltzmann steady state + bell-shaped tau)
// at one fixed gating step, as in NEURON's `usetable`: x_inf(V) and 1 - exp(-dt / tau(V))
// sampled every kGateTableStep_mV on [kGateTableVmin_mV, kGateTableVmax_mV] and linearly
// interpolated (error < 1e-5 for the Stage 1 gate set). Outside the range the exact formulas
// are used. Tables are owned per engine (no global state) and are pure functions of
// (spec, dt), so results stay deterministic.
inline constexpr double kGateTableVmin_mV = -150.0;
inline constexpr double kGateTableVmax_mV = 100.0;
inline constexpr double kGateTableStep_mV = 0.1;

struct GateTable {
    double key[6] = {};   // vh, k, tau vc, tau w, tau min, tau max
    bool inact = false;
    double dt_ms = 0.0;
    std::vector<double> data;  // interleaved (x_inf, decay) per grid point
};

class GateTableCache {
public:
    // Returns the table for the key, building it on first use (fn fills `data`).
    template <class BuildFn>
    const GateTable* get(const double (&key)[6], bool inact, double dt_ms, BuildFn&& build) {
        for (const std::unique_ptr<GateTable>& t : tables_) {
            if (t->inact == inact && t->dt_ms == dt_ms && t->key[0] == key[0] && t->key[1] == key[1] &&
                t->key[2] == key[2] && t->key[3] == key[3] && t->key[4] == key[4] && t->key[5] == key[5]) {
                return t.get();
            }
        }
        std::unique_ptr<GateTable> t(new GateTable);
        for (int i = 0; i < 6; ++i) t->key[i] = key[i];
        t->inact = inact;
        t->dt_ms = dt_ms;
        build(*t);
        tables_.push_back(std::move(t));
        return tables_.back().get();
    }
    void clear() noexcept { tables_.clear(); }

private:
    std::vector<std::unique_ptr<GateTable>> tables_;
};

struct KernelContext {
    SegmentHotSoA* hot = nullptr;
    std::vector<SegmentCold>* cold = nullptr;
    ModifierPoolCSR* mods = nullptr;
    SynapseHotCSR* syn = nullptr;
    PlasticitySoA* plastic = nullptr;   // Stage 2 slow plasticity state (synapse hooks only)
    BioRng* rng = nullptr;
    BioConstants k{kFaraday, kGasConst, kTemp37K};
    Tier tier = Tier::Fast;
    double dt_ms = kDtFastDefault_ms;       // integration step of this tier
    double gate_dt_ms = kDtFastDefault_ms;  // gating step (half step at t = 0)
    double t_ms = 0.0;
    uint64_t fast_step = 0;
    bool discontinuity = false;
    // Per-segment Bernoulli cache for the GHK exponential at V^n (fast tier only, else null).
    // Layout [seg * kGhkCacheStride + 4 * (|z| - 1) + k] with u = |z| F V / RT, k: 0 B(u),
    // 1 B(-u), 2 B'(u), 3 B'(-u) (all evaluated at |u|, see bernoulliPair). For negative z
    // use u -> -u (swap k 0 <-> 1 and 2 <-> 3).
    const double* ghk_cache = nullptr;
    // Per-engine gate lookup tables (fast tier only, else null: exact formulas are used).
    GateTableCache* gates = nullptr;
    // kFcToAmountScale / (z F) per ion (0 for z = 0): see commitIonFluxScaled.
    std::array<double, kIonCount> amount_per_pA_ms{};

    KernelContext() noexcept { setConstants(k); }

    void setConstants(const BioConstants& kc) noexcept {
        k = kc;
        for (int i = 0; i < kIonCount; ++i) {
            const int z = kIonValence[static_cast<std::size_t>(i)];
            amount_per_pA_ms[static_cast<std::size_t>(i)] =
                z == 0 ? 0.0 : kFcToAmountScale / (static_cast<double>(z) * kc.F);
        }
    }

    void flagDiscontinuity() noexcept { discontinuity = true; }

    // Non-ionic (or pre-committed) membrane current, outward positive.
    void addCurrent(uint32_t seg, double I_pA, double G_nS) noexcept {
        hot->I_buffer[seg] += I_pA;
        hot->G_buffer[seg] += G_nS;
    }

    // Ionic partial current: contributes to the membrane equation AND moves ions over dt.
    void addIonCurrent(uint32_t seg, int ion, double I_pA, double G_nS) noexcept {
        hot->I_buffer[seg] += I_pA;
        hot->G_buffer[seg] += G_nS;
        commitIonFluxScaled(*hot, seg, ion, I_pA, dt_ms, amount_per_pA_ms[static_cast<std::size_t>(ion)]);
    }
};

inline constexpr std::size_t kGhkCacheStride = 8;

// ER Ca2+ store volume / cytosolic volume (SERCA, leak and IP3R move Ca2+ conservatively into it).
inline constexpr double kErVolumeFraction = 0.1;

using ModifierKernelFn = void (*)(KernelContext& ctx, uint32_t begin, uint32_t end);
using SynapseKernelFn = void (*)(KernelContext& ctx);

struct ModifierKernelTable {
    std::array<ModifierKernelFn, kModTableSize> fast{};
    std::array<ModifierKernelFn, kModTableSize> medium{};
    std::array<ModifierKernelFn, kModTableSize> slow{};
    SynapseKernelFn synapse_slow = nullptr;    // spine CaMKII / calcineurin / BCM plasticity
    SynapseKernelFn synapse_medium = nullptr;  // optional 0.5 ms synapse hook (Stage 2 eligibility inputs)
};

// Corrected mechanism constants (audited defects; values live in BioUnits.hpp).
namespace Mech {
inline constexpr double KNA_NA_EC50_MM          = kKnaNaEc50_mM;        // #1
inline constexpr double KNA_HILL                = kKnaHill;
inline constexpr double CREB_CA_KD_MM           = kCrebCaKd_mM;         // #4
inline constexpr double KV7_PIP2_INIT           = kKv7Pip2Init;         // #5
inline constexpr double CAL_HCDI_INIT           = kCaLHcdiInit;         // #6
inline constexpr double NMDA_CDI_COAGONIST_INIT = kNmdaCdiCoagonistInit;// #3
inline constexpr double PMCA_ATP_PER_CA         = kPmcaAtpPerCa;        // #7
inline constexpr double ECB_TAU_MS              = kEcbTau_ms;           // #13
inline constexpr double NCX_CA_GUARD_MM         = kNcxCaGuard_mM;       // #11
inline constexpr double PUMP_GUARD_EPS          = kPumpGuardEpsilon;    // #12

// State slot conventions for mechanisms whose initial values were defective upstream.
inline constexpr int KV7_STATE_PIP2      = 6;
inline constexpr int CAL_STATE_HCDI      = 5;
inline constexpr int NMDA_STATE_CDI      = 4;

// Receptor activation slot read by the cascade kernels (occupancy / open fraction).
inline constexpr int RECEPTOR_STATE_ACT  = 0;

// Cx36 gap-junction unit: 30 channels * 14 pS (kGammaCx36_pS) = 0.42 nS reference.
inline constexpr double CX36_CHANNELS_PER_UNIT = 30.0;
inline constexpr double CX36_UNIT_G_NS = CX36_CHANNELS_PER_UNIT * kGammaCx36_pS * kPsToNs;
} // namespace Mech

// Default mechanism densities. Calibrated (see the calibration scenario in the Stage 1
// tests) so that a closed-ECS soma carrying K2P + NALCN + CLC-2 Cl leak + Na/K pump +
// PMCA + NCX + KCC2 + Ca leak + Ca buffer + ATP synthesis stays at the BioUnits resting
// concentrations with V_rest near -68 mV. All densities are per um^2 of membrane
// (receptors: per synapse). Because every flux of the rest set is proportional to
// membrane area the balance is independent of the compartment geometry.
namespace Defaults {
inline constexpr double kK2pDensity = 0.02;            // K2P channels / um^2 (14 pS each)
inline constexpr double kNalcnDensity = 0.0030108;     // NALCN channels / um^2 (27 pS each)
inline constexpr double kClLeakDensity = 0.0144327;    // CLC-2 type Cl- leak channels / um^2 (2.5 pS)
inline constexpr double kNakDensity = 583.467;         // Na/K pumps / um^2
inline constexpr double kPmcaDensity = 15.0;           // PMCA pumps / um^2
inline constexpr double kNcxDensity = 10.0;            // NCX exchangers / um^2
inline constexpr double kKcc2Density = 300.0;          // KCC2 transporters / um^2
inline constexpr double kCaLeakDensity = 0.000288258;  // Ca2+ leak channels / um^2 (1 pS)
inline constexpr double kCaBufferTotal_mM = 0.05;      // total buffer concentration (Kd 0.5 uM)
inline constexpr double kAtpSynthRate_per_s = 5.0;     // NB_SOMA_ATP: k in dATP/dt = k (5 - ATP)
// Excitable membrane (channels / um^2).
inline constexpr double kSomaNav16Density = 12.0;      // somatic Nav1.6
inline constexpr double kSomaKv11Density = 30.0;       // somatic Kv1.1
inline constexpr double kAisNav16Density = 150.0;      // AIS Nav1.6, inside [kAisNavDensityMin, kAisNavDensityMax]
inline constexpr double kAisKv11Density = 60.0;
inline constexpr double kAxonNav16Density = 40.0;
inline constexpr double kAxonKv11Density = 60.0;
// Synaptic receptor counts per synapse.
inline constexpr double kAmpaPerSynapse = 15.0;
inline constexpr double kNmdaPerSynapse = 10.0;
inline constexpr double kGabaaPerSynapse = 20.0;
} // namespace Defaults

// NMDA Mg2+ block from the live extracellular Mg2+ concentration (defect #3).
inline double nmdaMgBlock(double V_mV, double mg_out_mM) noexcept {
    return 1.0 / (1.0 + (mg_out_mM / kNmdaMgKd_mM) * bioExp(-kNmdaMgSlope_per_mV * V_mV));
}

// Default state vector for a freshly created modifier (fixes defective zero initialisers).
void initModifierState(uint8_t type, double* state) noexcept;

// Kernel table with all 48 Stage 1 mechanisms (provided by BioModifiers.cpp).
ModifierKernelTable makeStage1KernelTable();

} // namespace BioCore
