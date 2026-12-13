// BioCore - BioEngine.cpp: synchronous deterministic 3-rate engine.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

#include "BioCore/BioEngine.hpp"
#include "BioEngineDetail.hpp"

namespace BioCore {

namespace {

uint32_t ratioFor(double period_ms, double dt_ms) noexcept {
    const long long r = std::llround(period_ms / dt_ms);
    return r < 1 ? 1u : static_cast<uint32_t>(r);
}

constexpr uint32_t kSnapMagic = 0x4E534542u;   // "BESN"
constexpr uint32_t kSnapVersion = 1u;
constexpr uint32_t kSnapMaxStimuli = 1u << 16;
constexpr uint32_t kSnapMaxWheelSlots = 1u << 22;

} // namespace

BioEngine::BioEngine(const BioEngineConfig& config)
    : cfg_(config),
      k_(makeConstants(config.profile, config.temperature_K)),
      dt_fast_(config.dt_fast_ms > 0.0 ? config.dt_fast_ms : kDtFastDefault_ms),
      rng_(config.seed) {
    for (int ion = 0; ion < kIonCount; ++ion) {
        reservoir_[static_cast<std::size_t>(ion)] = kRestExtra[static_cast<std::size_t>(ion)];
    }
    recomputeRates();
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------
uint32_t BioEngine::addNeuron(uint8_t neuron_type) {
    if (finalized_) {
        error_ = "addNeuron after finalize";
        return kInvalidIndex;
    }
    neurons_.push_back(NeuronRecord{neuron_type, kInvalidIndex});
    return static_cast<uint32_t>(neurons_.size() - 1);
}

uint32_t BioEngine::addSegment(uint32_t neuron, const SegmentSpec& spec) {
    if (finalized_ || neuron >= neurons_.size()) {
        error_ = finalized_ ? "addSegment after finalize" : "addSegment: invalid neuron";
        return kInvalidIndex;
    }
    if (!(spec.radius_um > 0.0) || !std::isfinite(spec.radius_um) || !std::isfinite(spec.length_um) ||
        spec.length_um < 0.0 || !std::isfinite(spec.V_init_mV)) {
        error_ = "addSegment: invalid geometry or voltage";
        return kInvalidIndex;
    }
    const uint32_t idx = static_cast<uint32_t>(seg_specs_.size());
    seg_specs_.push_back(spec);
    seg_neuron_.push_back(neuron);
    if (spec.segment_type == SEG_TYPE_SOMA && neurons_[neuron].soma == kInvalidIndex) neurons_[neuron].soma = idx;
    return idx;
}

uint32_t BioEngine::connect(uint32_t seg_a, uint32_t seg_b, bool is_intracellular) {
    if (finalized_ || seg_a >= seg_specs_.size() || seg_b >= seg_specs_.size() || seg_a == seg_b) {
        error_ = "connect: invalid segments";
        return kInvalidIndex;
    }
    edges_.push_back(IntraEdge{seg_a, seg_b, is_intracellular});
    return static_cast<uint32_t>(edges_.size() - 1);
}

uint32_t BioEngine::addModifier(uint32_t seg, uint8_t type, double density,
                                std::initializer_list<double> state, uint32_t bound_synapse) {
    if (finalized_ || seg >= seg_specs_.size() || type >= kModTypeCount || !std::isfinite(density) ||
        state.size() > static_cast<std::size_t>(kMaxStateVars)) {
        error_ = "addModifier: invalid arguments";
        return kInvalidIndex;
    }
    PendingModifier pm{seg, type, density, {}, bound_synapse};
    // Always start from the mechanism's default state (defect-fixed initial values such as
    // Kv7 PIP2 = 1, Ca-L h_CDI = 1); an explicit state overrides only the slots it supplies.
    initModifierState(type, pm.state.data());
    std::size_t i = 0;
    for (double v : state) pm.state[i++] = v;
    pending_mods_.push_back(pm);
    return static_cast<uint32_t>(pending_mods_.size() - 1);
}

uint32_t BioEngine::addSynapse(const SynapseSpec& spec) {
    if (finalized_ || spec.pre_seg >= seg_specs_.size() || spec.post_seg >= seg_specs_.size() ||
        spec.type >= kSynapseTypeCount || spec.nt >= kNtCount || !std::isfinite(spec.weight) ||
        !std::isfinite(spec.delay_ms) || spec.delay_ms < 0.0 || spec.delay_ms > cfg_.max_synaptic_delay_ms) {
        error_ = "addSynapse: invalid arguments";
        return kInvalidIndex;
    }
    syn_specs_.push_back(spec);
    return static_cast<uint32_t>(syn_specs_.size() - 1);
}

bool BioEngine::finalize() {
    if (finalized_) return true;
    const std::size_t n = seg_specs_.size();
    if (n == 0) {
        error_ = "finalize: network has zero segments";
        return false;
    }

    // Segments.
    hot_.resize(n);
    cold_.assign(n, SegmentCold{});
    C_m_.assign(n, 0.0);
    ghk_cache_.assign(n * kGhkCacheStride, 0.0);
    sg_B_.assign(4 * n, 1.0);
    std::vector<SegmentGeometry> geom(n);
    std::vector<uint8_t> types(n);
    for (std::size_t s = 0; s < n; ++s) {
        const SegmentSpec& sp = seg_specs_[s];
        geom[s] = computeGeometry(sp.segment_type, sp.length_um, sp.radius_um);
        types[s] = sp.segment_type;
        const double C = geom[s].area_um2 * cfg_.specific_capacitance_pF_per_um2;
        C_m_[s] = C;
        hot_.C_m_inv[s] = 1.0 / C;
        hot_.area[s] = geom[s].area_um2;
        hot_.vol[s] = geom[s].vol_um3;
        hot_.vol_inv[s] = 1.0 / geom[s].vol_um3;
        hot_.vol_extra[s] = geom[s].vol_um3 * kExtraVolumeRatio;
        hot_.vol_extra_inv[s] = hot_.vol_extra[s] > 0.0 ? 1.0 / hot_.vol_extra[s] : 0.0;
        hot_.V_m[s] = sp.V_init_mV;
        for (int ion = 0; ion < kIonCount; ++ion) {
            hot_.intra(s, ion) = sp.intra[static_cast<std::size_t>(ion)];
            hot_.extra(s, ion) = sp.extra[static_cast<std::size_t>(ion)];
        }
        SegmentCold& c = cold_[s];
        c.id = static_cast<uint32_t>(s);
        c.neuron_id = seg_neuron_[s];
        c.segment_type = sp.segment_type;
        c.position = sp.position;
        c.direction = sp.direction;
        c.length = sp.length_um;
        c.radius = sp.radius_um;
        c.C_m = C;
        c.ATP_level = clampValue(sp.ATP_mM, kAtpMin_mM, kAtpMax_mM);
        c.temperature = cfg_.temperature_K;
    }

    if (!buildHinesTopology(geom, types, edges_, cfg_.axial_resistivity_OhmCm, topo_, &error_)) return false;
    ws_.resize(n);

    // Synapses (validated before modifiers so receptor bindings can be checked).
    const std::size_t ns = syn_specs_.size();
    syn_.resize(ns);
    gap_synapses_.clear();
    for (std::size_t i = 0; i < ns; ++i) {
        const SynapseSpec& sp = syn_specs_[i];
        syn_.pre_seg[i] = sp.pre_seg;
        syn_.post_seg[i] = sp.post_seg;
        syn_.type[i] = sp.type;
        syn_.nt[i] = sp.nt;
        syn_.weight[i] = sp.weight;
        syn_.delay_ms[i] = sp.delay_ms;
        syn_.RRP_max[i] = sp.RRP_max;
        syn_.RRP[i] = sp.RRP_max;
        syn_.RRP_recovery[i] = sp.RRP_recovery_per_ms;
        syn_.tau_clearance[i] = sp.tau_clearance_ms > 0.0 ? sp.tau_clearance_ms : kCleftTauGlu_ms;
        syn_.g_gap[i] = sp.g_gap_nS;
        const double Vb = hot_.V_m[sp.pre_seg];
        syn_.bouton_cav_m[i] = boltzmannAct(Vb, kCav21MVhalf_mV, kCav21MK_mV);
        syn_.bouton_cav_h[i] = boltzmannInact(Vb, kCav21HVhalf_mV, kCav21HK_mV);
        if (sp.type != SYNAPSE_TYPE_CHEMICAL) gap_synapses_.push_back(static_cast<uint32_t>(i));
    }
    syn_was_active_.assign(ns, 0u);
    bouton_pre_.assign(n, BoutonPre{0.0, 0.0, 0.0, 1.0, 1.0});
    bouton_epoch_.assign(n, 0u);
    bouton_epoch_now_ = 1;
    bouton_decay_ = {};
    clear_tau_key_.assign(ns, std::numeric_limits<double>::quiet_NaN());   // NaN: never matches
    clear_decay_.assign(ns, 0.0);
    clear_dt_key_ = -1.0;

    // Modifiers: physical order grouped by (type, segment, insertion).
    const std::size_t nm = pending_mods_.size();
    std::vector<uint32_t> perm(nm);
    std::iota(perm.begin(), perm.end(), 0u);
    std::stable_sort(perm.begin(), perm.end(), [this](uint32_t a, uint32_t b) {
        const PendingModifier& x = pending_mods_[a];
        const PendingModifier& y = pending_mods_[b];
        if (x.type != y.type) return x.type < y.type;
        return x.seg < y.seg;
    });
    mods_.resize(nm);
    for (std::size_t j = 0; j < nm; ++j) {
        const PendingModifier& pm = pending_mods_[perm[j]];
        if (pm.synapse != kInvalidIndex && pm.synapse >= ns) {
            error_ = "finalize: modifier bound to invalid synapse";
            return false;
        }
        mods_.type[j] = pm.type;
        mods_.segment[j] = pm.seg;
        mods_.synapse[j] = pm.synapse;
        mods_.density[j] = pm.density;
        for (int k = 0; k < kMaxStateVars; ++k) mods_.stateOf(j)[k] = pm.state[static_cast<std::size_t>(k)];
        ++mods_.type_begin[static_cast<std::size_t>(pm.type) + 1];
    }
    for (int t = 0; t < kModTableSize; ++t) {
        mods_.type_begin[static_cast<std::size_t>(t) + 1] += mods_.type_begin[static_cast<std::size_t>(t)];
    }
    // Per-segment view.
    seg_cursor_.assign(n + 1, 0u);
    rebuildSegmentIndex();

    // Stage 2: constant currents, reverse gather CSR, plasticity state (disabled by default).
    I_const_.assign(n, 0.0);
    syn_.post_seg_offset.assign(n + 1, 0u);
    gather_cursor_.assign(n + 1, 0u);
    rebuildGatherIndex();
    plastic_.resize(ns, neurons_.size());
    plastic_.enabled = false;
    for (std::size_t k = 0; k < neurons_.size(); ++k) plastic_.soma[k] = neurons_[k].soma;

    stim_active_.assign(stimuli_.size(), 0u);
    finalized_ = true;
    recomputeRates();
    force_smoothing_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------
void BioEngine::recomputeRates() {
    medium_ratio_ = ratioFor(kDtMedium_ms, dt_fast_);
    slow_ratio_ = ratioFor(kDtSlow_ms, dt_fast_);
    pacer_steps_per_period_ = ratioFor(kPacerPeriod3_ms, dt_fast_);
    if (!finalized_) return;
    int64_t max_ticks = static_cast<int64_t>(std::ceil(cfg_.max_synaptic_delay_ms / dt_fast_));
    for (std::size_t i = 0; i < syn_.count; ++i) {
        syn_.delay_ticks[i] = static_cast<int64_t>(std::llround(syn_.delay_ms[i] / dt_fast_));
        max_ticks = (std::max)(max_ticks, syn_.delay_ticks[i]);
    }
    wheel_.configure(static_cast<uint32_t>(max_ticks), cfg_.delay_slot_capacity);
}

bool BioEngine::setDtFast(double dt_ms) {
    if (!(dt_ms > 0.0) || dt_ms > 0.1 || !std::isfinite(dt_ms)) return false;
    if (wheel_.pending() != 0) return false;  // in-flight transmitter would be re-timed
    dt_fast_ = dt_ms;
    recomputeRates();
    force_smoothing_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Stimuli
// ---------------------------------------------------------------------------
void BioEngine::addCurrentStimulus(uint32_t seg, double amplitude_pA, double start_ms, double duration_ms) {
    if (!std::isfinite(amplitude_pA) || !std::isfinite(start_ms) || !(duration_ms > 0.0)) return;
    stimuli_.push_back(CurrentStimulus{seg, amplitude_pA, start_ms, start_ms + duration_ms});
    stim_active_.push_back(0u);
}

void BioEngine::clearCurrentStimuli() noexcept {
    stimuli_.clear();
    stim_active_.clear();
}

bool BioEngine::setConstantCurrent(uint32_t seg, double current_pA) noexcept {
    if (!finalized_ || seg >= I_const_.size() || !std::isfinite(current_pA)) return false;
    if (I_const_[seg] != current_pA) {
        I_const_[seg] = current_pA;
        force_smoothing_ = true;   // stimulus edge
    }
    return true;
}

void BioEngine::clearConstantCurrents() noexcept {
    for (std::size_t s = 0; s < I_const_.size(); ++s) {
        if (I_const_[s] != 0.0) force_smoothing_ = true;
        I_const_[s] = 0.0;
    }
}

void BioEngine::injectIon(uint32_t seg, int ion, double amount_mM, bool extracellular) {
    if (!finalized_ || seg >= hot_.count || ion < 0 || ion >= kIonCount || !std::isfinite(amount_mM)) return;
    double& c = extracellular ? hot_.extra(seg, ion) : hot_.intra(seg, ion);
    c = (std::max)(0.0, c + amount_mM);
}

void BioEngine::injectLigand(uint32_t seg, int nt, double amount_mM, bool intracellular) {
    if (!finalized_ || seg >= hot_.count || nt < 0 || nt >= kNtCount || !std::isfinite(amount_mM)) return;
    double& c = intracellular ? cold_[seg].intra_nt[static_cast<std::size_t>(nt)]
                              : cold_[seg].neurotransmitter[static_cast<std::size_t>(nt)];
    c = (std::max)(0.0, c + amount_mM);
}

// ---------------------------------------------------------------------------
// Integration
// ---------------------------------------------------------------------------
KernelContext BioEngine::makeContext(Tier tier, double dt_ms) {
    KernelContext ctx;
    ctx.hot = &hot_;
    ctx.cold = &cold_;
    ctx.mods = &mods_;
    ctx.syn = &syn_;
    ctx.plastic = &plastic_;
    ctx.rng = &rng_;
    ctx.setConstants(k_);
    ctx.tier = tier;
    ctx.dt_ms = dt_ms;
    ctx.gate_dt_ms = (tier == Tier::Fast && fast_step_counter_ == 0) ? 0.5 * dt_ms : dt_ms;
    ctx.t_ms = t_ms_;
    ctx.fast_step = fast_step_counter_;
    ctx.ghk_cache = (tier == Tier::Fast && !ghk_cache_.empty()) ? ghk_cache_.data() : nullptr;
    ctx.gates = (tier == Tier::Fast && cfg_.gate_tables) ? &gate_tables_ : nullptr;
    return ctx;
}

void BioEngine::refreshGhkCache() noexcept {
    const double scale = k_.F * 1e-3 / (k_.R * k_.T);
    for (std::size_t s = 0; s < hot_.count; ++s) {
        double* q = ghk_cache_.data() + s * kGhkCacheStride;
        // One expm1 per segment: |z| = 2 uses expm1(2a) = em1 (em1 + 2).
        const double u = scale * hot_.V_m[s];
        const double em1 = bioExpm1(std::abs(u));
        const BernoulliPair b1 = bernoulliPairFromExpm1(u, em1);
        const BernoulliPair b2 = bernoulliPairFromExpm1(2.0 * u, em1 * (em1 + 2.0));
        q[0] = b1.Bp;
        q[1] = b1.Bm;
        q[2] = b1.dBp;
        q[3] = b1.dBm;
        q[4] = b2.Bp;
        q[5] = b2.Bm;
        q[6] = b2.dBp;
        q[7] = b2.dBm;
    }
}

bool BioEngine::runKernels(Tier tier, double dt_ms) {
    const std::array<ModifierKernelFn, kModTableSize>& table =
        tier == Tier::Fast ? kernels_.fast : (tier == Tier::Medium ? kernels_.medium : kernels_.slow);
    KernelContext ctx = makeContext(tier, dt_ms);
    for (int t = 0; t < kModTableSize; ++t) {
        const ModifierKernelFn fn = table[static_cast<std::size_t>(t)];
        if (fn == nullptr) continue;
        const uint32_t b = mods_.typeBegin(static_cast<uint8_t>(t));
        const uint32_t e = mods_.typeEnd(static_cast<uint8_t>(t));
        if (e > b) fn(ctx, b, e);
    }
    if (tier == Tier::Medium && kernels_.synapse_medium != nullptr && syn_.count != 0) kernels_.synapse_medium(ctx);
    if (tier == Tier::Slow && kernels_.synapse_slow != nullptr && syn_.count != 0) kernels_.synapse_slow(ctx);
    return ctx.discontinuity;
}

const BioEngine::BoutonPre& BioEngine::boutonPre(uint32_t pre) noexcept {
    BoutonPre& b = bouton_pre_[pre];
    if (bouton_epoch_[pre] == bouton_epoch_now_) return b;
    bouton_epoch_[pre] = bouton_epoch_now_;
    // Quasi-static divider: V_b = (g_ax V_axon + g_K E_K + g_Na E_Na) / (g_ax + g_K + g_Na).
    const double E_K = nernst_mV(+1, hot_.intra(pre, ION_K), hot_.extra(pre, ION_K), k_);
    const double E_Na = nernst_mV(+1, hot_.intra(pre, ION_NA), hot_.extra(pre, ION_NA), k_);
    b.V_b = (kBoutonGAxial_pS * hot_.V_m[pre] + kBoutonGK_pS * E_K + kBoutonGNa_pS * E_Na) /
            (kBoutonGAxial_pS + kBoutonGK_pS + kBoutonGNa_pS);
    b.m_inf = boltzmannAct(b.V_b, kCav21MVhalf_mV, kCav21MK_mV);
    b.h_inf = boltzmannInact(b.V_b, kCav21HVhalf_mV, kCav21HK_mV);
    const BernoulliPair bern = bernoulliPair(2.0 * k_.F * (b.V_b * 1e-3) / (k_.R * k_.T));
    b.B_plus = bern.Bp;
    b.B_minus = bern.Bm;
    return b;
}

const BioEngine::BoutonDecay& BioEngine::boutonDecay(double dt_ms) noexcept {
    for (const BoutonDecay& d : bouton_decay_) {
        if (d.dt == dt_ms) return d;
    }
    BoutonDecay& d = bouton_decay_[static_cast<std::size_t>(bouton_decay_next_)];
    bouton_decay_next_ ^= 1;
    // Same factors as rushLarsen() / expDecay() for these constant time constants.
    auto rl = [dt_ms](double tau) { return (tau <= 1e-12 || dt_ms >= 37.0 * tau) ? 1.0 : -bioExpm1(-dt_ms / tau); };
    d.dt = dt_ms;
    d.m = rl(kCav21MTau_ms);
    d.h = rl(kCav21HTau_ms);
    d.ca = expDecay(dt_ms, kBoutonCaTau_ms);
    return d;
}

void BioEngine::boutonStep(uint32_t s, double dt_ms, bool allow_release) {
    const uint32_t pre = syn_.pre_seg[s];
    const BoutonPre& bp = boutonPre(pre);
    const BoutonDecay& dk = boutonDecay(dt_ms);

    // Cav2.1 m^2 h, both gates integrated (defect #14).
    double& m = syn_.bouton_cav_m[s];
    double& h = syn_.bouton_cav_h[s];
    m += (bp.m_inf - m) * dk.m;
    h += (bp.h_inf - h) * dk.h;
    const double open = m * m * h;

    double& ca = syn_.bouton_Ca[s];
    double& ca_o = hot_.extra(pre, ION_CA);
    const double vex = hot_.vol_extra[pre];
    // ghkCurrent_pA(P A, z = 2, V_b, ca, ca_o, 1, open) with the shared Bernoulli terms.
    const double zf = 2.0 * k_.F;
    const double I_Ca = kBoutonCav21PermArea_um3_per_ms * kBoutonCav21Count * open * kGhkToPa *
                        (zf * (ca * bp.B_minus - ca_o * bp.B_plus));
    // Influx: amount leaving the cleft-side ECS pool into the bouton microdomain (conservative).
    double n_in = -ionAmountFromCharge(I_Ca, 2, dt_ms, k_.F);   // > 0 for inward current
    n_in = (std::min)(n_in, ca_o * vex);                          // never overdraw the ECS pool
    ca += n_in / kBoutonVolume_um3;
    ca_o -= n_in / vex;
    // Clearance back to the ECS pool with exact exponential decay towards rest.
    const double ca_new = kBoutonCaRest_mM + (ca - kBoutonCaRest_mM) * dk.ca;
    const double n_out = (ca - ca_new) * kBoutonVolume_um3;
    ca = ca_new;
    ca_o += n_out / vex;

    if (!allow_release) return;
    // release_scale: presynaptic (retrograde eCB-LTD) scaling of the fusion rate; 1.0 is exact.
    const double rate = kReleaseRateMax_per_ms * hill(ca * kMmToUm, kSytKd_uM, kSytHill) * syn_.release_scale[s];
    const double released = syn_.RRP[s] * -bioExpm1(-rate * dt_ms);
    if (!(released > 1e-12)) return;
    syn_.RRP[s] -= released;
    const double amount = released * kVesicleNtAmount_mM * syn_.weight[s];
    const int64_t d = syn_.delay_ticks[s];
    wheel_.schedule(fast_step_counter_, static_cast<uint32_t>(d < 0 ? 0 : d), s, amount);
}

void BioEngine::updateActiveSynapsesFast() {
    syn_.active_count = 0;
    ++bouton_epoch_now_;   // new V^n: presynaptic bouton terms are recomputed on first use
    for (std::size_t i = 0; i < syn_.count; ++i) {
        if (syn_.type[i] != SYNAPSE_TYPE_CHEMICAL || syn_.syn_enabled[i] == 0u) continue;
        const bool active = hot_.V_m[syn_.pre_seg[i]] > kActiveSynVPre_mV ||
                            syn_.bouton_Ca[i] > kActiveSynCaFactor * kBoutonCaRest_mM ||
                            syn_.cleft_nt[i] > kActiveSynCleftMin_mM;
        // Accumulated over the whole medium window (reset by mediumTier()): a synapse that was
        // active on any fast step of the window is never integrated again at dt_med.
        if (active) syn_was_active_[i] = 1u;
        if (!active) continue;
        syn_.active[syn_.active_count++] = static_cast<uint32_t>(i);
        boutonStep(static_cast<uint32_t>(i), dt_fast_, true);
    }
}

void BioEngine::deliverDelayedTransmitter() {
    wheel_.drain(fast_step_counter_, [this](const DelayWheel::Event& ev) {
        // Cancelled events (pruned / rebound slots) and disabled slots are delivered nowhere.
        if (ev.synapse < syn_.count && syn_.syn_enabled[ev.synapse] != 0u) syn_.cleft_nt[ev.synapse] += ev.amount;
    });
    if (clear_dt_key_ != dt_fast_) {
        clear_dt_key_ = dt_fast_;
        std::fill(clear_tau_key_.begin(), clear_tau_key_.end(), std::numeric_limits<double>::quiet_NaN());
    }
    for (std::size_t a = 0; a < syn_.active_count; ++a) {
        const uint32_t i = syn_.active[a];
        const double tau = syn_.tau_clearance[i];
        if (!(tau == clear_tau_key_[i])) {   // first use, new tau or new dt (NaN never matches)
            clear_tau_key_[i] = tau;
            clear_decay_[i] = expDecay(dt_fast_, tau);
        }
        syn_.cleft_nt[i] *= clear_decay_[i];
    }
}

void BioEngine::stepFast() {
    if (!finalized_) return;
    const double dt = dt_fast_;
    const std::size_t n = hot_.count;
    bool smooth = force_smoothing_;

    // 1. Stimuli (evaluated at the step midpoint; edges trigger Rannacher smoothing).
    std::copy(I_const_.begin(), I_const_.end(), hot_.I_ext.begin());
    // Ionic tonic drive: the inward current enters as Na+, an outward one leaves as K+ (outward-positive
    // partial current -I, committed with the same conservative transfer as every channel flux).
    for (std::size_t s = 0; s < I_const_.size(); ++s) {
        const double I = I_const_[s];
        if (I == 0.0) continue;
        commitIonFlux(hot_, s, I > 0.0 ? ION_NA : ION_K, -I, dt, k_.F);
    }
    const double t_mid = t_ms_ + 0.5 * dt;
    for (std::size_t i = 0; i < stimuli_.size(); ++i) {
        const CurrentStimulus& st = stimuli_[i];
        if (st.segment >= n) continue;
        const bool on = t_mid >= st.start_ms && t_mid < st.end_ms;
        if (on) hot_.I_ext[st.segment] += st.amplitude_pA;
        if ((on ? 1u : 0u) != stim_active_[i]) smooth = true;
        stim_active_[i] = on ? 1u : 0u;
    }

    // 2. Membrane currents and gating (grouped-by-type kernels).
    hot_.I_buffer.fill(0.0);
    hot_.G_buffer.fill(0.0);
    refreshGhkCache();
    if (runKernels(Tier::Fast, dt)) smooth = true;
    for (std::size_t s = 0; s < n; ++s) {
        cold_[s].ATP_level = clampValue(cold_[s].ATP_level, kAtpMin_mM, kAtpMax_mM);
    }

    // 3. Explicit cyclic couplings: gap junctions and non-tree intracellular edges, I(V^n).
    for (uint32_t i : gap_synapses_) {
        const uint32_t a = syn_.pre_seg[i];
        const uint32_t b = syn_.post_seg[i];
        const double I = syn_.g_gap[i] * syn_.weight[i] * (hot_.V_m[a] - hot_.V_m[b]);
        hot_.I_buffer[a] += I;
        hot_.I_buffer[b] -= I;
    }
    for (const LoopEdge& e : topo_.loop_edges) {
        const double I = e.g_nS * (hot_.V_m[e.a] - hot_.V_m[e.b]);
        hot_.I_buffer[e.a] += I;
        hot_.I_buffer[e.b] -= I;
    }

    // 4. Hines cable step.
    VoltageStepInput in;
    in.C_m_pF = C_m_.data();
    in.I0_pA = hot_.I_buffer.data();
    in.G_nS = hot_.G_buffer.data();
    in.I_ext_pA = hot_.I_ext.data();
    in.dt_ms = dt;
    in.scheme = (smooth && cfg_.rannacher_smoothing) ? VoltageScheme::RannacherBackwardEuler
                                                    : VoltageScheme::CrankNicolson;
    hinesVoltageStep(topo_, ws_, in, hot_.V_m.data());

    // 5. Implicit Scharfetter-Gummel axial ion transport with V^{n+1}.
    if (cfg_.axial_ion_transport && (topo_.roots.size() < n || !topo_.loop_edges.empty())) {
        double* B1p = sg_B_.data();
        double* B1m = B1p + n;
        double* B2p = B1m + n;
        double* B2m = B2p + n;
        sgEdgeBernoulli12(topo_, k_, hot_.V_m.data(), B1p, B1m, B2p, B2m);
        for (int ion = 0; ion < kIonCount; ++ion) {
            const double D = kIonDiffusion[static_cast<std::size_t>(ion)];
            if (!(D > 0.0)) continue;
            const int z = kIonValence[static_cast<std::size_t>(ion)];
            const bool two = (z == 2 || z == -2);
            sgMolarTransportBEPrecomputed(topo_, ws_, z, D, k_, two ? B2p : B1p, two ? B2m : B1m,
                                          hot_.V_m.data(), hot_.vol.data(), hot_.intra_ions.data(),
                                          static_cast<std::size_t>(kIonCount), static_cast<std::size_t>(ion), dt);
        }
    }

    // 6. Active synapses: bouton microdomain, release, delayed delivery, cleft clearance.
    if (syn_.count != 0) {
        updateActiveSynapsesFast();
        deliverDelayedTransmitter();
    }

    // 7. Advance persistent counters, then multi-rate tiers.
    ++fast_step_counter_;
    t_ms_ += dt;
    force_smoothing_ = false;
    if (fast_step_counter_ % medium_ratio_ == 0) mediumTier();
    if (fast_step_counter_ % slow_ratio_ == 0) slowTier();
}

void BioEngine::mediumTier() {
    const double dt_med = static_cast<double>(medium_ratio_) * dt_fast_;
    ++medium_steps_;
    const double spine_decay = expDecay(dt_med, kSpineCaTau_ms);
    ++bouton_epoch_now_;   // bouton terms are recomputed from the current state
    for (std::size_t i = 0; i < syn_.count; ++i) {
        if (syn_.type[i] != SYNAPSE_TYPE_CHEMICAL || syn_.syn_enabled[i] == 0u) continue;
        // Vesicle priming.
        syn_.RRP[i] += (syn_.RRP_max[i] - syn_.RRP[i]) * -bioExpm1(-syn_.RRP_recovery[i] * dt_med);
        // Spine Ca2+ strictly from the exact accumulated Ca2+ receptor current (fC, outward +).
        const double n_in = -syn_.spine_ICa_accum[i] * kFcToAmountScale / (2.0 * k_.F);
        syn_.spine_ICa_accum[i] = 0.0;
        double ca = syn_.spine_Ca[i] + n_in / kSpineVolume_um3;
        ca = kSpineCaRest_mM + (ca - kSpineCaRest_mM) * spine_decay;
        syn_.spine_Ca[i] = (std::max)(0.0, ca);
        syn_.spine_Ca_avg_accum[i] += syn_.spine_Ca[i];
        // Inactive synapses relax at dt_med (L-stable Rush-Larsen / exact decay).
        if (syn_was_active_[i] == 0u) {
            boutonStep(static_cast<uint32_t>(i), dt_med, false);
            syn_.cleft_nt[i] *= expDecay(dt_med, syn_.tau_clearance[i]);
        }
        syn_was_active_[i] = 0u;   // start of the next medium window
    }
    if (syn_.count != 0) ++syn_.spine_avg_samples;

    if (cfg_.ecs_reservoir_volume_um3 > 0.0 && cfg_.ecs_reservoir_tau_ms > 0.0) {
        // Conservative shell <-> reservoir exchange: the amount one side gains the other loses.
        const double f = -bioExpm1(-dt_med / cfg_.ecs_reservoir_tau_ms);
        const double inv_res = 1.0 / cfg_.ecs_reservoir_volume_um3;
        for (std::size_t s = 0; s < hot_.count; ++s) {
            const double ve = hot_.vol_extra[s];
            for (int ion = 0; ion < kIonCount; ++ion) {
                double& c = hot_.extra(s, ion);
                double& r = reservoir_[static_cast<std::size_t>(ion)];
                const double n = (r - c) * f * ve * cfg_.ecs_reservoir_volume_um3 / (ve + cfg_.ecs_reservoir_volume_um3);
                c += n * hot_.vol_extra_inv[s];
                r -= n * inv_res;
            }
        }
    }
    if (cfg_.ecs_bath_relaxation) {
        const double f = -bioExpm1(-dt_med / cfg_.ecs_bath_tau_ms);
        for (std::size_t s = 0; s < hot_.count; ++s) {
            for (int ion = 0; ion < kIonCount; ++ion) {
                double& c = hot_.extra(s, ion);
                c += (kRestExtra[static_cast<std::size_t>(ion)] - c) * f;
            }
        }
    }

    runKernels(Tier::Medium, dt_med);
    for (std::size_t s = 0; s < hot_.count; ++s) {
        cold_[s].ATP_level = clampValue(cold_[s].ATP_level, kAtpMin_mM, kAtpMax_mM);
    }
}

void BioEngine::slowTier() {
    const double dt_slow = static_cast<double>(slow_ratio_) * dt_fast_;
    ++slow_steps_;
    runKernels(Tier::Slow, dt_slow);
    // The slow-window spine Ca2+ average has been consumed by the synapse hook.
    for (std::size_t i = 0; i < syn_.count; ++i) syn_.spine_Ca_avg_accum[i] = 0.0;
    syn_.spine_avg_samples = 0;
}

void BioEngine::run(uint64_t fast_steps) {
    for (uint64_t i = 0; i < fast_steps; ++i) stepFast();
}

uint32_t BioEngine::stepsForGameTick(uint64_t game_tick) const noexcept {
    // Bresenham: s_i = ceil((i+1) N / 3) - ceil(i N / 3), i = tick mod 3.
    const uint64_t N = pacer_steps_per_period_;
    const uint64_t i = game_tick % static_cast<uint64_t>(kPacerTicksPerPeriod);
    const uint64_t P = static_cast<uint64_t>(kPacerTicksPerPeriod);
    const uint64_t hi = ((i + 1) * N + P - 1) / P;
    const uint64_t lo = (i * N + P - 1) / P;
    return static_cast<uint32_t>(hi - lo);
}

uint32_t BioEngine::advanceGameTick() {
    const uint32_t steps = stepsForGameTick(game_tick_);
    run(steps);
    ++game_tick_;
    return steps;
}

// ---------------------------------------------------------------------------
// Observation
// ---------------------------------------------------------------------------
double BioEngine::totalAmount(int ion) const noexcept {
    if (ion < 0 || ion >= kIonCount) return 0.0;
    double sum = cfg_.ecs_reservoir_volume_um3 > 0.0
                     ? cfg_.ecs_reservoir_volume_um3 * reservoir_[static_cast<std::size_t>(ion)] : 0.0;
    for (std::size_t s = 0; s < hot_.count; ++s) {
        sum += hot_.vol[s] * hot_.intra(s, ion) + hot_.vol_extra[s] * hot_.extra(s, ion);
    }
    if (ion == ION_CA) {
        for (std::size_t i = 0; i < syn_.count; ++i) {
            if (syn_.type[i] == SYNAPSE_TYPE_CHEMICAL) sum += syn_.bouton_Ca[i] * kBoutonVolume_um3;
        }
    }
    return sum;
}

double BioEngine::conservedAmount(int ion) const noexcept {
    double sum = totalAmount(ion);
    if (ion != ION_CA) return sum;
    for (uint32_t i = mods_.typeBegin(MOD_CA_BUFFER); i < mods_.typeEnd(MOD_CA_BUFFER); ++i) {
        sum += mods_.stateOf(i)[0] * hot_.vol[mods_.segment[i]];
    }
    for (std::size_t s = 0; s < hot_.count; ++s) sum += kErVolumeFraction * hot_.vol[s] * cold_[s].ER_Ca2;
    return sum;
}

bool BioEngine::hasNonFinite() const noexcept {
    for (std::size_t s = 0; s < hot_.count; ++s) {
        if (!std::isfinite(hot_.V_m[s]) || !std::isfinite(cold_[s].ATP_level)) return true;
        for (int ion = 0; ion < kIonCount; ++ion) {
            if (!std::isfinite(hot_.intra(s, ion)) || !std::isfinite(hot_.extra(s, ion))) return true;
        }
    }
    for (std::size_t i = 0; i < syn_.count; ++i) {
        if (!std::isfinite(syn_.bouton_Ca[i]) || !std::isfinite(syn_.cleft_nt[i]) ||
            !std::isfinite(syn_.spine_Ca[i]) || !std::isfinite(syn_.RRP[i])) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Stage 2: dynamic synapse pool
// ---------------------------------------------------------------------------
void BioEngine::rebuildSegmentIndex() noexcept {
    // Counting sort of the modifiers by segment, stable in pool order (deterministic).
    const std::size_t n = hot_.count;
    for (std::size_t s = 0; s <= n; ++s) seg_cursor_[s] = 0u;
    for (std::size_t j = 0; j < mods_.count; ++j) ++seg_cursor_[mods_.segment[j] + 1];
    for (std::size_t s = 0; s < n; ++s) seg_cursor_[s + 1] += seg_cursor_[s];
    for (std::size_t s = 0; s < n; ++s) {
        hot_.mod_begin[s] = seg_cursor_[s];
        hot_.mod_end[s] = seg_cursor_[s + 1];
    }
    for (std::size_t j = 0; j < mods_.count; ++j) {
        mods_.seg_index[seg_cursor_[mods_.segment[j]]++] = static_cast<uint32_t>(j);
    }
}

void BioEngine::rebuildGatherIndex() noexcept {
    const std::size_t n = hot_.count;
    uint32_t* off = syn_.post_seg_offset.data();
    for (std::size_t g = 0; g <= n; ++g) off[g] = 0u;
    for (std::size_t i = 0; i < syn_.count; ++i) {
        if (syn_.type[i] == SYNAPSE_TYPE_CHEMICAL && syn_.syn_enabled[i] != 0u) ++off[syn_.post_seg[i] + 1];
    }
    for (std::size_t g = 0; g < n; ++g) off[g + 1] += off[g];
    for (std::size_t g = 0; g <= n; ++g) gather_cursor_[g] = off[g];
    for (std::size_t i = 0; i < syn_.count; ++i) {
        if (syn_.type[i] != SYNAPSE_TYPE_CHEMICAL || syn_.syn_enabled[i] == 0u) continue;
        syn_.post_seg_syn_idx[gather_cursor_[syn_.post_seg[i]]++] = static_cast<uint32_t>(i);
    }
    syn_.gather_count = off[n];
}

void BioEngine::returnBoutonCalcium(uint32_t s) noexcept {
    // The bouton microdomain is part of totalAmount(ION_CA): move its excess over rest back to the
    // extracellular shell it was drawn from (same arithmetic as the clearance in boutonStep()).
    const uint32_t pre = syn_.pre_seg[s];
    const double n_excess = (syn_.bouton_Ca[s] - kBoutonCaRest_mM) * kBoutonVolume_um3;
    syn_.bouton_Ca[s] = kBoutonCaRest_mM;
    if (n_excess != 0.0) hot_.extra(pre, ION_CA) += n_excess / hot_.vol_extra[pre];
}

bool BioEngine::setSynapseEnabled(uint32_t s, bool enabled) noexcept {
    if (!finalized_ || s >= syn_.count || syn_.type[s] != SYNAPSE_TYPE_CHEMICAL) return false;
    syn_.syn_enabled[s] = enabled ? 1u : 0u;
    syn_was_active_[s] = 0u;
    rebuildGatherIndex();
    return true;
}

bool BioEngine::retireSynapse(uint32_t s) noexcept {
    if (!finalized_ || s >= syn_.count || syn_.type[s] != SYNAPSE_TYPE_CHEMICAL) return false;
    returnBoutonCalcium(s);
    syn_.cleft_nt[s] = 0.0;
    syn_.spine_ICa_accum[s] = 0.0;
    syn_.syn_enabled[s] = 0u;
    syn_was_active_[s] = 0u;
    for (std::size_t j = 0; j < mods_.count; ++j) {
        if (mods_.synapse[j] == s) mods_.stateOf(j)[Mech::RECEPTOR_STATE_ACT] = 0.0;
    }
    wheel_.cancelSynapse(s);
    rebuildGatherIndex();
    return true;
}

bool BioEngine::rebindSynapse(uint32_t s, uint32_t new_pre, uint32_t new_post, double weight,
                              double delay_ms) noexcept {
    if (!finalized_ || s >= syn_.count || syn_.type[s] != SYNAPSE_TYPE_CHEMICAL || new_pre >= hot_.count ||
        new_post >= hot_.count || !std::isfinite(weight) || !std::isfinite(delay_ms) || delay_ms < 0.0 ||
        delay_ms > cfg_.max_synaptic_delay_ms) {
        return false;
    }
    const int64_t ticks = static_cast<int64_t>(std::llround(delay_ms / dt_fast_));
    if (ticks < 0 || ticks >= static_cast<int64_t>(wheel_.slots())) return false;
    returnBoutonCalcium(s);   // exact Ca2+ bookkeeping even if the slot was still live
    wheel_.cancelSynapse(s);
    syn_.pre_seg[s] = new_pre;
    syn_.post_seg[s] = new_post;
    syn_.delay_ms[s] = delay_ms;
    syn_.delay_ticks[s] = ticks;
    syn_.weight[s] = weight;
    clear_tau_key_[s] = std::numeric_limits<double>::quiet_NaN();
    // Fresh synapse state.
    const double Vb = hot_.V_m[new_pre];
    syn_.RRP[s] = syn_.RRP_max[s];
    syn_.bouton_cav_m[s] = boltzmannAct(Vb, kCav21MVhalf_mV, kCav21MK_mV);
    syn_.bouton_cav_h[s] = boltzmannInact(Vb, kCav21HVhalf_mV, kCav21HK_mV);
    syn_.spine_Ca[s] = kSpineCaRest_mM;
    syn_.spine_Ca_avg_accum[s] = 0.0;
    syn_.spine_ICa_accum[s] = 0.0;
    syn_.spine_camkii[s] = 0.0;
    syn_.spine_calcineurin[s] = 0.0;
    syn_.elig_ltp[s] = 0.0;
    syn_.elig_ltd[s] = 0.0;
    syn_.syn_tag[s] = 0.0;
    syn_.rho[s] = 0.0;
    syn_.cleft_nt[s] = 0.0;
    syn_was_active_[s] = 0u;
    for (std::size_t j = 0; j < mods_.count; ++j) {
        if (mods_.synapse[j] != s) continue;
        mods_.segment[j] = new_post;
        initModifierState(mods_.type[j], mods_.stateOf(j));
    }
    rebuildSegmentIndex();
    rebuildGatherIndex();
    return true;
}

// ---------------------------------------------------------------------------
// Stage 2: snapshots
// ---------------------------------------------------------------------------
void BioEngine::captureEngineSnapshot(std::vector<uint8_t>& out) const {
    detail::SnapWriter w(out);
    const std::size_t n = hot_.count, nm = mods_.count, ns = syn_.count, nn = neurons_.size();
    w.u32(kSnapMagic);
    w.u32(kSnapVersion);
    w.u32(static_cast<uint32_t>(n));
    w.u32(static_cast<uint32_t>(nm));
    w.u32(static_cast<uint32_t>(ns));
    w.u32(static_cast<uint32_t>(nn));
    // Clocks, counters, BioRng, smoothing flag.
    w.f64(dt_fast_);
    w.f64(t_ms_);
    w.u64(fast_step_counter_);
    w.u64(game_tick_);
    w.u64(medium_steps_);
    w.u64(slow_steps_);
    w.u8(force_smoothing_ ? 1u : 0u);
    for (uint64_t v : rng_.s) w.u64(v);
    // Segments.
    w.f64s(hot_.V_m.data(), n);
    w.f64s(hot_.intra_ions.data(), n * kIonCount);
    w.f64s(hot_.extra_ions.data(), n * kIonCount);
    w.f64s(I_const_.data(), n);
    w.f64s(reservoir_.data(), kIonCount);
    w.f64s(hot_.I_buffer.data(), n);   // last step's membrane current (exported by .bion v14 bodies)
    for (const SegmentCold& c : cold_) {
        w.f64(c.ATP_level);
        w.f64(c.ER_Ca2);
        w.f64(c.transcription_signal);
        w.f64s(c.intra_nt.data(), kNtCount);
        w.f64s(c.neurotransmitter.data(), kNtCount);
    }
    // Modifiers (types and synapse bindings are structure checks).
    w.u8s(mods_.type.data(), nm);
    w.u32s(mods_.synapse.data(), nm);
    w.u32s(mods_.segment.data(), nm);
    w.f64s(mods_.density.data(), nm);
    w.f64s(mods_.state.data(), nm * kMaxStateVars);
    // Synapses.
    w.u8s(syn_.type.data(), ns);
    w.u8s(syn_.nt.data(), ns);
    w.u32s(syn_.pre_seg.data(), ns);
    w.u32s(syn_.post_seg.data(), ns);
    const AlignedBuffer<double>* const syn_f64[] = {
        &syn_.weight, &syn_.delay_ms, &syn_.RRP, &syn_.RRP_max, &syn_.RRP_recovery, &syn_.bouton_Ca,
        &syn_.bouton_cav_m, &syn_.bouton_cav_h, &syn_.spine_Ca, &syn_.spine_Ca_avg_accum, &syn_.spine_ICa_accum,
        &syn_.spine_camkii, &syn_.spine_calcineurin, &syn_.elig_ltp, &syn_.elig_ltd, &syn_.syn_tag, &syn_.rho,
        &syn_.cleft_nt, &syn_.tau_clearance, &syn_.g_gap, &syn_.release_scale};
    for (const AlignedBuffer<double>* a : syn_f64) w.f64s(a->data(), ns);
    w.u8s(syn_.syn_enabled.data(), ns);
    w.u8s(syn_was_active_.data(), ns);
    w.u32(syn_.spine_avg_samples);
    // Timed stimuli.
    w.u32(static_cast<uint32_t>(stimuli_.size()));
    for (std::size_t i = 0; i < stimuli_.size(); ++i) {
        w.u32(stimuli_[i].segment);
        w.f64(stimuli_[i].amplitude_pA);
        w.f64(stimuli_[i].start_ms);
        w.f64(stimuli_[i].end_ms);
        w.u8(stim_active_[i]);
    }
    // DelayWheel: pending events per slot, in delivery order.
    w.u32(wheel_.slots());
    for (uint32_t sl = 0; sl < wheel_.slots(); ++sl) {
        const uint32_t c = wheel_.countAt(sl);
        w.u32(c);
        for (uint32_t i = 0; i < c; ++i) {
            w.u32(wheel_.eventAt(sl, i).synapse);
            w.f64(wheel_.eventAt(sl, i).amount);
        }
    }
    // PlasticitySoA.
    const PlasticitySoA& P = plastic_;
    w.u8(P.enabled ? 1u : 0u);
    w.f64s(P.w_init.data(), ns);
    w.f64s(P.w_late.data(), ns);
    w.f64s(P.dw_early.data(), ns);
    w.f64s(P.ecb_ltd.data(), ns);
    w.f64s(P.glu_integral.data(), ns);
    w.u8s(P.flags.data(), ns);
    w.u8s(P.weak_rounds.data(), ns);
    w.u32s(P.soma.data(), nn);
    w.u32s(P.spike_window.data(), nn);
    w.f64s(P.rate_ema_hz.data(), nn);
    w.f64s(P.rate_target_hz.data(), nn);
    w.f64s(P.w_exc_cap.data(), nn);
    w.f64s(P.coact.data(), nn * nn);
}

bool BioEngine::restoreEngineSnapshot(const uint8_t* data, std::size_t size) {
    if (!finalized_ || data == nullptr) return false;
    if (!transferSnapshot(data, size, false)) return false;   // validate everything first
    return transferSnapshot(data, size, true);
}

bool BioEngine::transferSnapshot(const uint8_t* data, std::size_t size, bool apply) {
    detail::SnapReader r(data, size, apply);
    const std::size_t n = hot_.count, nm = mods_.count, ns = syn_.count, nn = neurons_.size();
    const uint32_t n32 = static_cast<uint32_t>(n), ns32 = static_cast<uint32_t>(ns);
    uint32_t magic = 0, version = 0, cn = 0, cnm = 0, cns = 0, cnn = 0;
    if (!r.u32(magic) || !r.u32(version) || !r.u32(cn) || !r.u32(cnm) || !r.u32(cns) || !r.u32(cnn)) return false;
    if (magic != kSnapMagic || version != kSnapVersion || cn != n || cnm != nm || cns != ns || cnn != nn) return false;

    double dt = 0.0, t = 0.0;
    uint64_t fsc = 0, gt = 0, ms = 0, ss = 0;
    uint8_t smooth = 0;
    std::array<uint64_t, 4> rng{};
    if (!r.f64(dt) || !r.f64(t) || !r.u64(fsc) || !r.u64(gt) || !r.u64(ms) || !r.u64(ss) || !r.u8(smooth)) return false;
    for (uint64_t& v : rng) {
        if (!r.u64(v)) return false;
    }
    if (!(dt > 0.0) || dt > 0.1 || smooth > 1u || t < 0.0) return false;
    if (apply) {
        if (dt != dt_fast_) {
            dt_fast_ = dt;
            recomputeRates();   // tier ratios, pacer, delay ticks and wheel slots for this dt
        }
        t_ms_ = t;
        fast_step_counter_ = fsc;
        game_tick_ = gt;
        medium_steps_ = ms;
        slow_steps_ = ss;
        force_smoothing_ = smooth != 0u;
        setRngState(rng);
    }

    // Segments. Domain bounds: concentrations (intra, extra, reservoir) are finite and >= 0.
    constexpr double kFiniteMax = std::numeric_limits<double>::max();
    if (!r.f64s(hot_.V_m.data(), n) || !r.f64sIn(hot_.intra_ions.data(), n * kIonCount, 0.0, kFiniteMax) ||
        !r.f64sIn(hot_.extra_ions.data(), n * kIonCount, 0.0, kFiniteMax) || !r.f64s(I_const_.data(), n) ||
        !r.f64sIn(reservoir_.data(), kIonCount, 0.0, kFiniteMax) || !r.f64s(hot_.I_buffer.data(), n)) {
        return false;
    }
    for (SegmentCold& c : cold_) {
        if (!r.f64s(&c.ATP_level, 1) || !r.f64s(&c.ER_Ca2, 1) || !r.f64s(&c.transcription_signal, 1) ||
            !r.f64s(c.intra_nt.data(), kNtCount) || !r.f64s(c.neurotransmitter.data(), kNtCount)) {
            return false;
        }
    }
    // Modifiers.
    if (!r.expectU8s(mods_.type.data(), nm) || !r.expectU32s(mods_.synapse.data(), nm) ||
        !r.u32s(mods_.segment.data(), nm, n32, false) || !r.f64s(mods_.density.data(), nm) ||
        !r.f64s(mods_.state.data(), nm * kMaxStateVars)) {
        return false;
    }
    // Synapses.
    if (!r.expectU8s(syn_.type.data(), ns) || !r.expectU8s(syn_.nt.data(), ns) ||
        !r.u32s(syn_.pre_seg.data(), ns, n32, false) || !r.u32s(syn_.post_seg.data(), ns, n32, false)) {
        return false;
    }
    AlignedBuffer<double>* const syn_f64[] = {
        &syn_.weight, &syn_.delay_ms, &syn_.RRP, &syn_.RRP_max, &syn_.RRP_recovery, &syn_.bouton_Ca,
        &syn_.bouton_cav_m, &syn_.bouton_cav_h, &syn_.spine_Ca, &syn_.spine_Ca_avg_accum, &syn_.spine_ICa_accum,
        &syn_.spine_camkii, &syn_.spine_calcineurin, &syn_.elig_ltp, &syn_.elig_ltd, &syn_.syn_tag, &syn_.rho,
        &syn_.cleft_nt, &syn_.tau_clearance, &syn_.g_gap, &syn_.release_scale};
    for (AlignedBuffer<double>* a : syn_f64) {
        // Delays stay inside [0, max_synaptic_delay_ms], so the wheel has ceil(max / dt) + 1 slots;
        // weights are >= 0 and cleft clearance time constants > 0.
        double lo = -kFiniteMax, hi = kFiniteMax;   // finite
        if (a == &syn_.delay_ms) hi = cfg_.max_synaptic_delay_ms;
        if (a == &syn_.delay_ms || a == &syn_.weight) lo = 0.0;
        if (a == &syn_.tau_clearance) lo = std::numeric_limits<double>::min();
        if (!r.f64sIn(a->data(), ns, lo, hi)) return false;
    }
    if (!r.u8s(syn_.syn_enabled.data(), ns, 1u) || !r.u8s(syn_was_active_.data(), ns, 1u)) return false;
    uint32_t samples = 0;
    if (!r.u32(samples)) return false;
    if (apply) syn_.spine_avg_samples = samples;

    // Timed stimuli (restored allocation-free up to the current capacity, else they grow once).
    uint32_t n_stim = 0;
    if (!r.u32(n_stim) || n_stim > kSnapMaxStimuli) return false;
    if (apply) {
        stimuli_.clear();
        stim_active_.clear();
    }
    for (uint32_t i = 0; i < n_stim; ++i) {
        uint32_t seg = 0;
        double amp = 0.0, start = 0.0, end = 0.0;
        uint8_t act = 0;
        if (!r.u32(seg) || !r.f64(amp) || !r.f64(start) || !r.f64(end) || !r.u8(act)) return false;
        if (seg >= n32 || act > 1u) return false;
        if (apply) {
            stimuli_.push_back(CurrentStimulus{seg, amp, start, end});
            stim_active_.push_back(act);
        }
    }

    // DelayWheel. With every delay <= max_synaptic_delay_ms, recomputeRates() gives exactly
    // ceil(max_synaptic_delay_ms / dt) + 1 slots for the snapshot dt.
    uint32_t slots = 0;
    if (!r.u32(slots) || slots > kSnapMaxWheelSlots) return false;
    const double expect_slots = std::ceil(cfg_.max_synaptic_delay_ms / dt) + 1.0;
    if (static_cast<double>(slots) != expect_slots) return false;
    if (apply) {
        recomputeRates();
        if (slots != wheel_.slots()) return false;   // cannot happen after a successful dry run
        wheel_.clearPending();
    }
    for (uint32_t sl = 0; sl < slots; ++sl) {
        uint32_t c = 0;
        if (!r.u32(c) || c > ns32) return false;
        for (uint32_t i = 0; i < c; ++i) {
            uint32_t syn = 0;
            double amount = 0.0;
            if (!r.u32(syn) || !r.f64(amount)) return false;
            if (!(syn < ns32 || syn == kInvalidIndex)) return false;
            if (apply && !wheel_.appendRaw(sl, DelayWheel::Event{syn, amount})) return false;
        }
    }

    // PlasticitySoA.
    PlasticitySoA& P = plastic_;
    uint8_t en = 0;
    if (!r.u8(en) || en > 1u) return false;
    if (apply) P.enabled = en != 0u;
    if (!r.f64s(P.w_init.data(), ns) || !r.f64s(P.w_late.data(), ns) || !r.f64s(P.dw_early.data(), ns) ||
        !r.f64s(P.ecb_ltd.data(), ns) || !r.f64s(P.glu_integral.data(), ns) || !r.u8s(P.flags.data(), ns, 0xFFu) ||
        !r.u8s(P.weak_rounds.data(), ns, 0xFFu) || !r.u32s(P.soma.data(), nn, n32, true) ||
        !r.u32s(P.spike_window.data(), nn, 0xFFFFFFFFu, false) || !r.f64s(P.rate_ema_hz.data(), nn) ||
        !r.f64s(P.rate_target_hz.data(), nn) || !r.f64s(P.w_exc_cap.data(), nn) ||
        !r.f64s(P.coact.data(), nn * nn)) {
        return false;
    }
    if (!r.atEnd()) return false;

    if (apply) {
        // Derived state: per-segment modifier view, gather CSR, delay ticks, caches.
        rebuildSegmentIndex();
        rebuildGatherIndex();
        for (std::size_t i = 0; i < ns; ++i) {
            syn_.delay_ticks[i] = static_cast<int64_t>(std::llround(syn_.delay_ms[i] / dt_fast_));
        }
        std::fill(clear_tau_key_.begin(), clear_tau_key_.end(), std::numeric_limits<double>::quiet_NaN());
        clear_dt_key_ = -1.0;
        bouton_decay_ = {};
        ++bouton_epoch_now_;
    }
    return true;
}

} // namespace BioCore
