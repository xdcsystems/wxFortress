// BioCore - BioPlasticity.cpp: Stage 2 synapse hooks (medium: spine CaMKII / calcineurin and the
// perisynaptic glutamate integral; slow: eligibility, DA x DARPP-32 gated early plasticity,
// tagging, retrograde eCB-LTD, homeostatic scaling, iSTDP, coactivity). See BioPlasticity.hpp.
//
// Ion conservation: nothing here writes an ion pool; the only engine state written is the
// synapse weight, release_scale, the plasticity arrays and SegmentCold::neurotransmitter.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "BioCore/BioMath.hpp"
#include "BioCore/BioPlasticity.hpp"

namespace BioCore {
namespace Plasticity {

namespace {

// State vector of the first modifier of `type` on segment `seg`, or nullptr.
const double* findModifierState(const KernelContext& c, uint32_t seg, uint8_t type) noexcept {
    for (uint32_t k = c.hot->mod_begin[seg]; k < c.hot->mod_end[seg]; ++k) {
        const uint32_t j = c.mods->seg_index[k];
        if (c.mods->type[j] == type) return c.mods->stateOf(j);
    }
    return nullptr;
}

inline double hillUm(double ca_uM, double kd, double n) noexcept { return hill((std::max)(0.0, ca_uM), kd, n); }

// 0.5 ms, live chemical synapses: spine CaMKII / calcineurin from the instantaneous spine Ca2+
// (Rush-Larsen). Integrating the steep Hill-4 / Hill-3 activations at the medium tier keeps the
// brief NMDA Ca2+ transients; a slow-window (25 ms) mean would understate them (Jensen).
// Glutamatergic synapses also add their cleft glutamate integral (mM * ms).
void synapseMediumKernel(KernelContext& c) {
    PlasticitySoA& P = *c.plastic;
    if (!P.enabled) return;
    SynapseHotCSR& S = *c.syn;
    const double f_camkii = rushLarsenFactor(c.dt_ms, kCamkiiTau_ms);
    const double f_can = rushLarsenFactor(c.dt_ms, kCanTau_ms);
    for (std::size_t i = 0; i < S.count; ++i) {
        if (S.syn_enabled[i] == 0u || S.type[i] != SYNAPSE_TYPE_CHEMICAL) continue;
        const double ca_uM = S.spine_Ca[i] * kMmToUm;
        S.spine_camkii[i] = rushLarsenApply(S.spine_camkii[i], hillUm(ca_uM, kCamkiiKd_uM, kCamkiiHill), f_camkii);
        S.spine_calcineurin[i] = rushLarsenApply(S.spine_calcineurin[i], hillUm(ca_uM, kCanKd_uM, kCanHill), f_can);
        if (S.nt[i] == NT_GLUTAMATE) P.glu_integral[i] += S.cleft_nt[i] * c.dt_ms;
    }
}

// Neuron rates (EMA) and pairwise coactivity from the spike counts of the last slow window.
void updateRatesAndCoactivity(PlasticitySoA& P, double dt) {
    const std::size_t nn = P.neuron_count;
    const double f_rate = -bioExpm1(-dt / kTauRate_ms);
    const double f_coact = -bioExpm1(-dt / kTauCoact_ms);
    for (std::size_t n = 0; n < nn; ++n) {
        const double inst = static_cast<double>(P.spike_window[n]) * 1000.0 / dt;
        P.rate_ema_hz[n] += (inst - P.rate_ema_hz[n]) * f_rate;
    }
    for (std::size_t a = 0; a < nn; ++a) {
        const bool fa = P.spike_window[a] != 0u;
        double* row = P.coact.data() + a * nn;
        for (std::size_t b = 0; b < nn; ++b) {
            const double x = (fa && b != a && P.spike_window[b] != 0u) ? 1.0 : 0.0;
            row[b] += (x - row[b]) * f_coact;
        }
    }
}

// Perisynaptic glutamate pool per postsynaptic segment: dC/dt = f J - C / tau with J the mean
// cleft glutamate of the window (exact for a piecewise-constant J).
void updateSpillover(KernelContext& c, double dt) {
    PlasticitySoA& P = *c.plastic;
    const SynapseHotCSR& S = *c.syn;
    std::vector<SegmentCold>& cold = *c.cold;
    const double decay = bioExp(-dt / kTauSpill_ms);
    for (SegmentCold& sc : cold) sc.neurotransmitter[NT_GLUTAMATE] *= decay;
    const double gain = kGluSpillFraction * kTauSpill_ms * (1.0 - decay) / dt;
    for (std::size_t i = 0; i < S.count; ++i) {
        if (P.glu_integral[i] == 0.0) continue;
        if (S.syn_enabled[i] != 0u) cold[S.post_seg[i]].neurotransmitter[NT_GLUTAMATE] += gain * P.glu_integral[i];
        P.glu_integral[i] = 0.0;
    }
}

void synapseSlowKernel(KernelContext& c) {
    PlasticitySoA& P = *c.plastic;
    if (!P.enabled) return;
    SynapseHotCSR& S = *c.syn;
    const std::vector<SegmentCold>& cold = *c.cold;
    const double dt = c.dt_ms;

    updateRatesAndCoactivity(P, dt);
    updateSpillover(c, dt);

    const double f_elig = rushLarsenFactor(dt, kEligTau_ms);
    const double f_ecb = rushLarsenFactor(dt, kTauEcbLtd_ms);
    const double f_irelax = rushLarsenFactor(dt, kIstdpRelaxTau_ms);
    const double tag_decay = bioExp(-dt / kTauTag_ms);
    const double can_rest = hillUm(kSpineCaRest_mM * kMmToUm, kCanKd_uM, kCanHill);

    for (std::size_t n = 0; n < P.neuron_count; ++n) P.exc_sum[n] = 0.0;

    for (std::size_t i = 0; i < S.count; ++i) {
        if (S.syn_enabled[i] == 0u || S.type[i] != SYNAPSE_TYPE_CHEMICAL) continue;
        // 1. CaMKII / calcineurin (integrated at the medium tier) -> eligibility.
        const double ltp_drive = S.spine_camkii[i];
        const double ltd_drive = (std::max)(0.0, S.spine_calcineurin[i] - can_rest) * (1.0 - S.spine_camkii[i]);
        S.elig_ltp[i] = rushLarsenApply(S.elig_ltp[i], ltp_drive, f_elig);
        S.elig_ltd[i] = rushLarsenApply(S.elig_ltd[i], ltd_drive, f_elig);

        const uint8_t fl = P.flags[i];
        const uint32_t post_n = cold[S.post_seg[i]].neuron_id;
        const bool valid_post = post_n < P.neuron_count;
        const bool inhibitory = (fl & SYN_FLAG_INHIBITORY) != 0u;
        const bool plastic = (fl & SYN_FLAG_PLASTIC) != 0u && valid_post;

        // 2. Three-factor early plasticity (excitatory): phasic-DA gate, DA x DARPP-32 balance.
        if (plastic && !inhibitory) {
            const uint32_t soma = P.soma[post_n];
            double sig = 0.0, gate = 0.5, phasic = 0.0;
            if (soma != kInvalidIndex) {
                const double da = (std::max)(0.0, cold[soma].neurotransmitter[NT_DOPAMINE]);
                phasic = clampValue((da - kDaPhasicThresh_mM) / kDaPhasicSpan_mM, 0.0, 1.0);
                sig = da / (da + kDaKd_mM);
                const double* darpp = findModifierState(c, soma, MOD_PP1_INHIBITOR_DARPP32);
                if (darpp != nullptr) {
                    const double p34 = (std::max)(0.0, darpp[0]), p75 = (std::max)(0.0, darpp[1]);
                    gate = p34 + p75 > 0.0 ? p34 / (p34 + p75) : 0.5;
                }
            }
            if ((fl & SYN_FLAG_DA_INVERT) != 0u) sig = 1.0 - sig;
            // Without phasic dopamine dw_early is left exactly as it is.
            if (phasic > 0.0) {
                const double g_ltp = (0.5 + sig) * (0.5 + gate);
                const double g_ltd = (1.5 - sig) * (1.5 - gate);
                // Multiplicative soft bounds: LTP scales with the headroom to kWMax, LTD with the weight
                // (relative to the synapse's initial weight), so every synapse has a stable fixed point.
                const double w_late = P.w_late[i];
                const double w_eff = clampValue(w_late + P.dw_early[i], kWMin, kWMax);
                const double w_ref = (std::max)(P.w_init[i], kSoftBoundFloor);
                const double ltp_room = (kWMax - w_eff) / kWMax;
                const double ltd_load = w_eff / w_ref;
                double dw = phasic * dt *
                            (kEtaLtp_per_ms * g_ltp * S.elig_ltp[i] * ltp_room - kEtaLtd_per_ms * g_ltd * S.elig_ltd[i] * ltd_load);
                dw = clampValue(P.dw_early[i] + dw, kWMin - w_late, kWMax - w_late);
                P.dw_early[i] = dw;
            }
        }
        // 3. Tag.
        if (std::abs(P.dw_early[i]) > kThetaTag) {
            S.syn_tag[i] = 1.0;
        } else {
            S.syn_tag[i] *= tag_decay;
        }
        // 4. Retrograde eCB-LTD -> release_scale.
        if ((fl & SYN_FLAG_ECB) != 0u) {
            const double* cb1 = findModifierState(c, S.post_seg[i], MOD_NT_RECEPTOR_CB1);
            const double act = cb1 != nullptr ? cb1[Mech::RECEPTOR_STATE_ACT] : 0.0;
            const double drive = clampValue((act - kCb1Rest) / kCb1Span, 0.0, 1.0);
            P.ecb_ltd[i] = rushLarsenApply(P.ecb_ltd[i], drive, f_ecb);
            S.release_scale[i] = clampValue(kReleaseScaleMax - (kReleaseScaleMax - kReleaseScaleMin) * P.ecb_ltd[i],
                                            kReleaseScaleMin, kReleaseScaleMax);
        }
        if (!plastic) continue;
        const double target = P.rate_target_hz[post_n];
        const double ratio = target > 0.0 ? P.rate_ema_hz[post_n] / target : 1.0;
        if (!inhibitory) {
            // 5. Multiplicative homeostatic scaling of the late weight.
            const double factor = clampValue(1.0 + kHomeoGain_per_ms * dt * (1.0 - ratio), kHomeoFactorMin, kHomeoFactorMax);
            P.w_late[i] = clampValue(P.w_late[i] * factor, kWMin, kWMax);
            P.exc_sum[post_n] += P.w_late[i];
            continue;
        }
        if ((fl & SYN_FLAG_ISTDP) != 0u) {
            // 6. iSTDP: PV/FSI -> excitatory inhibition grows while the target runs away.
            if (ratio > kIstdpRateFactor) {
                P.w_late[i] = (std::min)(kWMax, P.w_late[i] + kIstdpEta_per_ms * dt * (ratio - kIstdpRateFactor) * P.w_init[i]);
            } else {
                P.w_late[i] = rushLarsenApply(P.w_late[i], P.w_init[i], f_irelax);
            }
        }
    }

    // 7. Per-neuron cap on the excitatory late-weight sum, then the effective weights.
    for (std::size_t i = 0; i < S.count; ++i) {
        if (S.syn_enabled[i] == 0u || S.type[i] != SYNAPSE_TYPE_CHEMICAL) continue;
        const uint8_t fl = P.flags[i];
        if ((fl & SYN_FLAG_PLASTIC) == 0u) continue;
        const uint32_t post_n = cold[S.post_seg[i]].neuron_id;
        if (post_n >= P.neuron_count) continue;
        if ((fl & SYN_FLAG_INHIBITORY) == 0u) {
            const double cap = P.w_exc_cap[post_n], sum = P.exc_sum[post_n];
            if (cap > 0.0 && sum > cap) P.w_late[i] *= cap / sum;
        }
        S.weight[i] = clampValue(P.w_late[i] + P.dw_early[i], kWMin, kWMax);
    }
    for (std::size_t n = 0; n < P.neuron_count; ++n) P.spike_window[n] = 0u;
}

} // namespace

void installStage2PlasticityKernels(ModifierKernelTable& table) noexcept {
    table.synapse_medium = &synapseMediumKernel;
    table.synapse_slow = &synapseSlowKernel;
}

} // namespace Plasticity
} // namespace BioCore
