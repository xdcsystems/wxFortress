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

#include "BioCore/BioMath.hpp"
#include "BioCore/BioSolvers.hpp"
#include "BioCore/BioTypes.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace BioCore {

enum class Tier : uint8_t {
    Fast = 0,    // dt_fast (0.025 or 0.05 ms): gating, currents, active synapses
    Medium = 1,  // 0.5 ms: RRP refill, spine Ca, homeostasis
    Slow = 2     // 25 ms: second messengers, kinases, transcription, plasticity
};

struct KernelContext {
    SegmentHotSoA* hot = nullptr;
    std::vector<SegmentCold>* cold = nullptr;
    ModifierPoolCSR* mods = nullptr;
    SynapseHotCSR* syn = nullptr;
    BioRng* rng = nullptr;
    BioConstants k{kFaraday, kGasConst, kTemp37K};
    Tier tier = Tier::Fast;
    double dt_ms = kDtFastDefault_ms;       // integration step of this tier
    double gate_dt_ms = kDtFastDefault_ms;  // gating step (half step at t = 0)
    double t_ms = 0.0;
    uint64_t fast_step = 0;
    bool discontinuity = false;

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
        commitIonFlux(*hot, seg, ion, I_pA, dt_ms, k.F);
    }
};

using ModifierKernelFn = void (*)(KernelContext& ctx, uint32_t begin, uint32_t end);
using SynapseKernelFn = void (*)(KernelContext& ctx);

struct ModifierKernelTable {
    std::array<ModifierKernelFn, kModTableSize> fast{};
    std::array<ModifierKernelFn, kModTableSize> medium{};
    std::array<ModifierKernelFn, kModTableSize> slow{};
    SynapseKernelFn synapse_slow = nullptr;  // spine CaMKII / calcineurin / BCM plasticity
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
} // namespace Mech

// NMDA Mg2+ block from the live extracellular Mg2+ concentration (defect #3).
inline double nmdaMgBlock(double V_mV, double mg_out_mM) noexcept {
    return 1.0 / (1.0 + (mg_out_mM / kNmdaMgKd_mM) * std::exp(-kNmdaMgSlope_per_mV * V_mV));
}

// Default state vector for a freshly created modifier (fixes defective zero initialisers).
void initModifierState(uint8_t type, double* state) noexcept;

// Kernel table with all 48 Stage 1 mechanisms (provided by BioModifiers.cpp).
ModifierKernelTable makeStage1KernelTable();

} // namespace BioCore
