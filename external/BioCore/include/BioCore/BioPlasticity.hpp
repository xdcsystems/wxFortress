// BioCore - BioPlasticity.hpp: Stage 2 synaptic plasticity kernels on top of the Stage 1 cascades.
//
// The rules read the existing Stage 1 state instead of duplicating it:
//   * spine Ca2+ (NMDA Ca2+ current only, Stage 1 defect #14) -> spine CaMKII / calcineurin
//     (integrated at the medium tier from the instantaneous spine Ca2+) -> LTP / LTD eligibility
//     (SynapseHotCSR::spine_camkii, spine_calcineurin, elig_ltp, elig_ltd);
//   * third factor: dw_early changes only during phasic dopamine at the postsynaptic soma (DA above
//     kDaPhasicThresh_mM, one-sided); its LTP / LTD balance is set by the DA signal and DARPP-32
//     p-Thr34 vs p-Thr75 (MOD_PP1_INHIBITOR_DARPP32, kDarpp32Slow), with multiplicative soft bounds
//     (LTP ~ headroom to kWMax, LTD ~ w / w_init);
//   * synaptic tag (SynapseHotCSR::syn_tag) set by |dw_early| > kThetaTag, decays with kTauTag_ms;
//   * retrograde eCB-LTD: perisynaptic glutamate spill-over drives MOD_NT_RECEPTOR_MGLUR5 ->
//     MOD_PLC_IP3_DAG -> MOD_ECB_SYNTHESIS -> MOD_NT_RECEPTOR_CB1 on the postsynaptic segment; the CB1
//     activation above its tonic level feeds a slow trace (kTauEcbLtd_ms) mapped into
//     SynapseHotCSR::release_scale in [kReleaseScaleMin, kReleaseScaleMax];
//   * homeostasis: multiplicative scaling of excitatory w_late towards the firing-rate target,
//     a per-neuron excitatory weight cap, and iSTDP on PV/FSI -> excitatory synapses;
//   * pCREB (MOD_NB_CREB_TRANSCRIPTION -> SegmentCold::transcription_signal of the soma) gates
//     capture in consolidation (BioCuratorBrain::consolidateStep).
// The kernels run only when PlasticitySoA::enabled is set and never touch ion pools. The constants
// are calibrated on the Curator circuit (BioCuratorBrain) at dt 0.05 ms.
#pragma once

#include <cstdint>

#include "BioCore/BioModifiers.hpp"

namespace BioCore {
namespace Plasticity {

// Weight bounds and early -> late cascade.
inline constexpr double kWMin = 0.0;
inline constexpr double kWMax = 4.0;
inline constexpr double kThetaTag = 0.04;            // |dw_early| that sets the tag
inline constexpr double kTauTag_ms = 300000.0;
inline constexpr double kTauEarlyDecay_ms = 180000.0; // untagged dw_early decay in consolidation
inline constexpr double kThetaCreb = 0.078;          // pCREB needed for capture / sprouting
inline constexpr double kAlphaCapture = 0.6;          // fraction of dw_early moved into w_late

// Spine Ca2+ -> CaMKII / calcineurin (uM) and eligibility.
inline constexpr double kCamkiiKd_uM = 3.5;
inline constexpr double kCamkiiHill = 4.0;
inline constexpr double kCamkiiTau_ms = 100.0;
inline constexpr double kCanKd_uM = 1.5;
inline constexpr double kCanHill = 3.0;
inline constexpr double kCanTau_ms = 200.0;
inline constexpr double kEligTau_ms = 1000.0;
inline constexpr double kEtaLtp_per_ms = 2.0e-4;
inline constexpr double kEtaLtd_per_ms = 4.0e-4;
inline constexpr double kSoftBoundFloor = 0.1;       // weight scale of the LTD soft bound (sprouted / small w_init)
inline constexpr double kDaKd_mM = 2.0e-4;            // dopamine signal d = DA / (DA + Kd)
// Phasic dopamine gate of the early phase: g = clamp((DA - thresh) / span, 0, 1), one-sided, so the
// tonic level, its resting fluctuations and the DA-free cells (DA = 0) never change dw_early.
inline constexpr double kDaPhasicThresh_mM = 5.0e-4;
inline constexpr double kDaPhasicSpan_mM = 5.0e-4;

// Retrograde eCB-LTD.
inline constexpr double kTauEcbLtd_ms = 4000.0;       // in [2000, 8000] ms
inline constexpr double kCb1Rest = 0.35;              // tonic CB1 activation (no LTD below it)
inline constexpr double kCb1Span = 0.35;              // CB1 activation range mapped onto 0..1
inline constexpr double kReleaseScaleMax = 0.85;
inline constexpr double kReleaseScaleMin = 0.15;
inline constexpr double kGluSpillFraction = 0.25;     // cleft glutamate reaching perisynaptic mGluR5
inline constexpr double kTauSpill_ms = 100.0;

// Homeostasis.
inline constexpr double kTauRate_ms = 30000.0;
inline constexpr double kHomeoGain_per_ms = 2.0e-5;
inline constexpr double kHomeoFactorMin = 0.995;
inline constexpr double kHomeoFactorMax = 1.005;
inline constexpr double kExcCapFactor = 1.5;          // W_max = factor * initial excitatory sum
inline constexpr double kIstdpRateFactor = 2.5;       // iSTDP above 2.5 x r_target
inline constexpr double kIstdpEta_per_ms = 2.0e-5;
inline constexpr double kIstdpRelaxTau_ms = 60000.0;

// Structural plasticity.
inline constexpr double kPruneFraction = 0.05;        // w_late < 0.05 w_init counts as weak
inline constexpr uint8_t kPruneRounds = 3;
inline constexpr double kTauCoact_ms = 10000.0;
inline constexpr double kThetaForm = 0.05;            // pairwise coactivity needed to sprout

// Installs the Stage 2 synapse hooks (synapse_medium, synapse_slow) into a kernel table.
void installStage2PlasticityKernels(ModifierKernelTable& table) noexcept;

} // namespace Plasticity
} // namespace BioCore
