// BioCore - BioCuratorBrain.cpp: the Stage 2 Curator microcircuit (see BioCuratorBrain.hpp).
//
// Construction (reset): the 24 blueprint cells of the preset (with_dendrite / with_ais /
// with_axon_bouton per cell: 3 x 4 + 18 x 3 + 3 x 2 = 72 segments), the Stage 1 cascade partners
// the Stage 2 rules read (MOD_NB_CREB_TRANSCRIPTION on every soma; MOD_NT_RECEPTOR_MGLUR5,
// MOD_PLC_IP3_DAG, MOD_ECB_SYNTHESIS and MOD_NT_RECEPTOR_CB1 on postsynaptic segments of eCB tracts),
// 216 synapses of the tract table, then 168 preallocated spare slots (120 excitatory AMPA + NMDA,
// 48 inhibitory GABA-A, disabled, weight 0). Segment binding: pre = bouton if present else AIS,
// post = dendrite if present else soma. Every compartment also carries the low-affinity alpha3
// Na/K-ATPase (activity reserve), and the engine runs with the conservative ECS reservoir.
//
// stepSync: per-tick inputs set the Poisson rates of brief ionic somatic kicks (engine constant
// currents, never stimulus-list entries; BioRng draws), then bio_duration_ms / dt fast steps run
// with somatic spike detection; after every engine slow step the volume dopamine / serotonin
// pools are updated from the VTA / DRN spikes (dopamine is written to M2 / M3 / VTA segments only,
// never to the LC_Salience somata).
//
// Scale invariance (watchdog tiers 200 / 100 / 50 / 25 ms per call): one-shot flags are held for
// 200 ms of biological time, and the votes / tactic / pressure / synchrony / salience readouts
// come from a rolling 40 x 5 ms window of the latest 200 ms of spikes, never from one call alone.
//
// Ion conservation: the kicks move Na+ between a segment and its own shell, the shells exchange
// with the counted reservoir, and retireSynapse() / rebindSynapse() move the bouton Ca2+ excess
// back to its extracellular shell exactly: BioEngine::conservedAmount() is invariant.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "BioCore/BioBlueprints.hpp"
#include "BioCore/BioCuratorBrain.hpp"
#include "BioCore/BioEngine.hpp"
#include "BioCore/BioModifiers.hpp"
#include "BioCore/BioPlasticity.hpp"
#include "BioCuratorBrainDetail.hpp"
#include "BioEngineDetail.hpp"

namespace BioCore {

namespace {

using detail::CuratorState;
using detail::kCuratorCells;
using detail::kCuratorTracts;
using detail::kN;

constexpr double kSpikeOn_mV = -20.0;
constexpr double kSpikeOff_mV = -40.0;
constexpr double kMaxDelay_ms = 5.0;
constexpr double kEcsReservoir_um3 = 2.0e6;
constexpr double kEcsReservoirTau_ms = 200.0;
constexpr double kNakA3Density = 1500.0;   // pumps / um^2 (alpha1 blueprint density: 583)
constexpr double kSpareDelay_ms = 1.0;
constexpr double kSproutDelay_ms = 1.5;
constexpr double kSproutWeightExc = 0.45;
constexpr double kSproutWeightInh = 0.3;

// Volume transmission.
constexpr double kDaPerSpike_mM = 8.0e-5;
constexpr double kTauDa_ms = 300.0;
constexpr double kVtaReward_hz = 32.0;   // reward burst on top of the VTA kick rate (overcomes D2-GIRK)
constexpr double kHtPerSpike_mM = 2.0e-5;
constexpr double kTauHt_ms = 500.0;
constexpr double kTauNe_ms = 400.0;
constexpr double kLcRateRef_hz = 15.0;
constexpr double kDaRef_mM = 2.0e-4;     // normalized level 0.5 at the tonic reference
constexpr double kHtRef_mM = 5.0e-5;
constexpr double kEcbRef_mM = 2.5e-4;
constexpr double kDominantMin = 0.6;
// Sustained resonance (x4+ chain: resonance_norm = (mult - 1) / 7, x4 = 3 / 7 = 0.4286, x3 = 2 / 7 stays
// out) adds a gentle tonic VTA drive: kVtaStreakX4_hz on reaching x4, ramping linearly to kVtaStreakX8_hz
// at x8. It stays well below the phasic reward burst so the streak never saturates the DA pool.
constexpr double kVtaStreakResMin = 0.42;
constexpr double kVtaStreakResX4 = 3.0 / 7.0;
constexpr double kVtaStreakX4_hz = 8.0;
constexpr double kVtaStreakX8_hz = 24.0;
static_assert(kVtaStreakResMin < kVtaStreakResX4 && kVtaStreakX4_hz < kVtaStreakX8_hz && kVtaStreakX8_hz < kVtaReward_hz,
              "the streak drive steps in at x4 and stays below the reward burst");
constexpr uint32_t kCuratorWinMagic = 0x31575243u;   // "CRW1": readout window + flag holds tail
constexpr double kMaxDtFast_ms = 0.1;                 // BioEngine::setDtFast() ceiling
static_assert(CURATOR_FLAG_REWARD == 1u << 0 && CURATOR_FLAG_PUNISH == 1u << 1 && CURATOR_FLAG_STAGE_CLEARED == 1u << 2 &&
                  CURATOR_FLAG_LIFE_LOST == 1u << 3 && detail::kFlagHoldSlots == 4u,
              "flag bit b is hold slot b");

// Background kick width.
constexpr double kKick_ms = 2.0;
constexpr uint32_t kSyncPairs[][2] = {{0, 1}, {4, 5}, {6, 7}, {13, 14}, {16, 17}, {18, 19}, {20, 21}, {22, 23}};

constexpr uint8_t kInhibitoryFlags = SYN_FLAG_INHIBITORY;
constexpr uint8_t kSlotFreeMarker = 1u;   // v14 body: SynapseRecord::refractory of a free pool slot
constexpr uint32_t kCuratorBlockMagic = 0x42525543u;   // "CURB"

bool isInhibitoryCell(uint32_t n) noexcept { return n < kN && kCuratorCells[n].inhibitory; }

bool isFastSpiking(uint32_t n) noexcept {
    return n < kN && (kCuratorCells[n].type == CellType::Basket_PV || kCuratorCells[n].type == CellType::FS_Striatal);
}

double clamp01(double x) noexcept { return std::isfinite(x) ? clampValue(x, 0.0, 1.0) : 0.0; }

uint32_t popcount64(uint64_t x) noexcept {
    uint32_t c = 0;
    while (x != 0u) {
        x &= x - 1u;
        ++c;
    }
    return c;
}

// Synapse flags of a slot connecting cell `pre` to cell `post`.
uint8_t slotFlags(uint32_t pre, uint32_t post, bool lock, bool ecb_post) noexcept {
    uint8_t f = SYN_FLAG_PLASTIC;
    if (lock) f |= SYN_FLAG_STRUCTURAL_LOCK;
    if (isInhibitoryCell(pre)) {
        f |= SYN_FLAG_INHIBITORY;
        if (isFastSpiking(pre) && !isInhibitoryCell(post)) f |= SYN_FLAG_ISTDP;
        return f;
    }
    if (ecb_post) f |= SYN_FLAG_ECB;
    if (post < kN && kCuratorCells[post].type == CellType::MSN_D2) f |= SYN_FLAG_DA_INVERT;
    return f;
}

std::array<double, 4> ionTotals(const BioEngine& e) noexcept {
    return {e.conservedAmount(ION_NA), e.conservedAmount(ION_K), e.conservedAmount(ION_CA), e.conservedAmount(ION_CL)};
}

double conservationError(const CuratorState& st) noexcept {
    const std::array<double, 4> now = ionTotals(st.engine);
    double worst = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
        if (st.total0[i] > 0.0) worst = (std::max)(worst, std::abs(now[i] - st.total0[i]) / st.total0[i]);
    }
    return worst;
}

// Tract-table lookup (pre, post) -> lock flag of the preset.
bool presetLock(uint32_t pre, uint32_t post) noexcept {
    for (const detail::CuratorTract& t : kCuratorTracts) {
        if (t.pre == pre && t.post == post) return (t.flags & detail::TRACT_LOCK) != 0u;
    }
    return false;
}

// ---- Construction ----------------------------------------------------------------------------
BioEngineConfig curatorConfig(uint64_t seed) noexcept {
    BioEngineConfig cfg;
    cfg.dt_fast_ms = kCuratorDtFast_ms;
    cfg.seed = seed;
    cfg.max_synaptic_delay_ms = kMaxDelay_ms;
    cfg.delay_slot_capacity = kCuratorMaxSynapses;   // one event per synapse per tick: never grows
    cfg.ecs_bath_relaxation = false;                  // closed system: exact ion bookkeeping
    cfg.ecs_reservoir_volume_um3 = kEcsReservoir_um3;  // conservative bulk ECS (K+ clearance)
    cfg.ecs_reservoir_tau_ms = kEcsReservoirTau_ms;
    return cfg;
}

void addNeuromodTarget(std::array<uint32_t, detail::kMaxNeuromodTargets>& list, uint32_t& n, uint32_t seg) noexcept {
    if (seg == kInvalidIndex || n >= list.size()) return;
    list[n++] = seg;
}

std::unique_ptr<CuratorState> buildPreset(uint64_t seed) {
    std::unique_ptr<CuratorState> sp(new CuratorState(curatorConfig(seed)));
    CuratorState& st = *sp;
    BioEngine& e = st.engine;
    st.seed = seed;

    // 1. Cells.
    for (uint32_t n = 0; n < kN; ++n) {
        const detail::CuratorCellSpec& c = kCuratorCells[n];
        BlueprintPlacement pl;
        const uint32_t grid_col = n % 6u, grid_row = n / 6u;   // 6 x 4 layout
        pl.origin = Vec3{60.0 * static_cast<double>(grid_col), 80.0 * static_cast<double>(grid_row), 0.0};
        pl.with_ais = true;
        pl.with_dendrite = c.comps != detail::CuratorComp::TwoSeg;
        pl.with_axon_bouton = c.comps == detail::CuratorComp::FourSeg;
        st.cells[n] = buildCell(e, c.type, pl);
        const BuiltCell& b = st.cells[n];
        st.pre_seg[n] = b.bouton != kInvalidIndex ? b.bouton : b.ais;
        st.post_seg[n] = b.dendrite != kInvalidIndex ? b.dendrite : b.soma;
    }

    // 2. Stage 1 cascade partners read by the Stage 2 rules.
    std::array<bool, kN> ecb_post{};
    for (const detail::CuratorTract& t : kCuratorTracts) {
        if ((t.flags & detail::TRACT_ECB) != 0u) ecb_post[t.post] = true;
    }
    for (uint32_t n = 0; n < kN; ++n) {
        e.addModifier(st.cells[n].soma, MOD_NB_CREB_TRANSCRIPTION, 1.0);
        // Activity reserve: the low-Na-affinity alpha3 Na/K-ATPase (Km 25 mM) on every compartment
        // keeps the Na+ load of sustained firing and synaptic input bounded (near-silent at rest).
        const BuiltCell& b = st.cells[n];
        for (const uint32_t seg : {b.soma, b.dendrite, b.ais, b.bouton}) {
            if (seg != kInvalidIndex) e.addModifier(seg, MOD_PUMP_NAK_A3, kNakA3Density);
        }
        // Tactical (M3) somata already receive volume dopamine: D1 -> cAMP / PKA lets it raise their
        // pCREB (CREB activity scales with 1 + PKA), so rewarded M3 LTP can be captured.
        if (kCuratorCells[n].module == CuratorModule::Tactical) {
            e.addModifier(b.soma, MOD_NT_RECEPTOR_D1, 1.0);
            e.addModifier(b.soma, MOD_CAMP_PKA, 1.0);
        }
        if (!ecb_post[n]) continue;
        const uint32_t seg = st.post_seg[n];
        e.addModifier(seg, MOD_NT_RECEPTOR_MGLUR5, 1.0);
        e.addModifier(seg, MOD_PLC_IP3_DAG, 1.0);
        e.addModifier(seg, MOD_ECB_SYNTHESIS, 1.0);
        e.addModifier(seg, MOD_NT_RECEPTOR_CB1, 1.0);
        addNeuromodTarget(st.ecb_segments, st.n_ecb_segments, seg);
    }

    // 3. Synapses of the tract table, then the spare pool.
    std::array<uint8_t, kCuratorMaxSynapses> flags{};
    uint32_t s = 0;
    auto addSyn = [&](uint32_t pre_seg, uint32_t post_seg, bool inhibitory, double w, double delay) {
        SynapseSpec spec;
        spec.pre_seg = pre_seg;
        spec.post_seg = post_seg;
        spec.nt = inhibitory ? NT_GABA : NT_GLUTAMATE;
        spec.weight = w;
        spec.delay_ms = delay;
        spec.tau_clearance_ms = inhibitory ? kCleftTauGaba_ms : kCleftTauGlu_ms;
        const uint32_t id = e.addSynapse(spec);
        if (id == kInvalidIndex) return id;
        if (inhibitory) {
            e.addModifier(post_seg, MOD_NT_RECEPTOR_GABAA, Defaults::kGabaaPerSynapse, {}, id);
        } else {
            e.addModifier(post_seg, MOD_NT_RECEPTOR_AMPA, Defaults::kAmpaPerSynapse, {}, id);
            e.addModifier(post_seg, MOD_NT_RECEPTOR_NMDA, Defaults::kNmdaPerSynapse, {}, id);
        }
        return id;
    };
    for (const detail::CuratorTract& t : kCuratorTracts) {
        for (uint32_t c = 0; c < t.contacts; ++c) {
            const double delay = 1.0 + 0.25 * static_cast<double>((t.pre * 7u + t.post * 3u + c) % 5u);
            const uint32_t id = addSyn(st.pre_seg[t.pre], st.post_seg[t.post], isInhibitoryCell(t.pre), t.weight, delay);
            if (id != s) return nullptr;
            flags[s++] = slotFlags(t.pre, t.post, (t.flags & detail::TRACT_LOCK) != 0u,
                                   (t.flags & detail::TRACT_ECB) != 0u);
        }
    }
    // Spare receptors sit on the Str_FSI AIS (no cascade modifiers there) until a slot sprouts.
    const uint32_t spare_post = st.cells[8].ais;
    for (uint32_t k = 0; k < kCuratorSpareExc + kCuratorSpareInh; ++k) {
        const bool inh = k >= kCuratorSpareExc;
        const uint32_t id = addSyn(st.pre_seg[inh ? 2u : 0u], spare_post, inh, 0.0, kSpareDelay_ms);
        if (id != s) return nullptr;
        flags[s++] = inh ? kInhibitoryFlags : uint8_t{0};
    }
    if (!e.finalize()) return nullptr;
    ModifierKernelTable table = makeStage1KernelTable();
    Plasticity::installStage2PlasticityKernels(table);
    e.setKernelTable(table);

    // 4. Pool state, plasticity arrays, homeostatic targets.
    SynapseHotCSR& S = e.synapses();
    PlasticitySoA& P = e.plasticity();
    for (uint32_t i = kCuratorInitialSynapses; i < kCuratorMaxSynapses; ++i) S.syn_enabled[i] = 0u;
    e.setSynapseEnabled(kCuratorMaxSynapses - 1u, false);   // rebuilds the gather CSR once
    for (uint32_t i = 0; i < kCuratorMaxSynapses; ++i) {
        P.flags[i] = flags[i];
        P.w_init[i] = S.weight[i];
        P.w_late[i] = S.weight[i];
        if ((flags[i] & SYN_FLAG_ECB) != 0u) S.release_scale[i] = Plasticity::kReleaseScaleMax;
    }
    for (uint32_t n = 0; n < kN; ++n) {
        P.rate_target_hz[n] = kCuratorCells[n].rate_target_hz;
        P.rate_ema_hz[n] = kCuratorCells[n].rate_target_hz;
    }
    for (uint32_t i = 0; i < kCuratorInitialSynapses; ++i) {
        if ((flags[i] & SYN_FLAG_INHIBITORY) != 0u) continue;
        const uint32_t post_n = e.cold()[S.post_seg[i]].neuron_id;
        P.w_exc_cap[post_n] += Plasticity::kExcCapFactor * S.weight[i];
    }
    P.enabled = true;
    for (uint32_t k = 0; k < kCuratorSpareExc; ++k) st.free_exc[k] = kCuratorInitialSynapses + kCuratorSpareExc - 1u - k;
    for (uint32_t k = 0; k < kCuratorSpareInh; ++k) st.free_inh[k] = kCuratorMaxSynapses - 1u - k;
    st.n_free_exc = kCuratorSpareExc;
    st.n_free_inh = kCuratorSpareInh;

    // 5. Volume-transmission targets. Dopamine: M2 / M3 somata and dendrites and the VTA somata
    //    (D2 autoreceptors); never N20 / N21 (LC_Salience carries D2-GIRK on its soma).
    for (uint32_t n = 4; n <= 15; ++n) {
        addNeuromodTarget(st.da_targets, st.n_da_targets, st.cells[n].soma);
        addNeuromodTarget(st.da_targets, st.n_da_targets, st.cells[n].dendrite);
    }
    addNeuromodTarget(st.da_targets, st.n_da_targets, st.cells[16].soma);
    addNeuromodTarget(st.da_targets, st.n_da_targets, st.cells[17].soma);
    //    Serotonin: DRN somata (5-HT1A autoreceptors), striatum and memory somata.
    addNeuromodTarget(st.ht_targets, st.n_ht_targets, st.cells[18].soma);
    addNeuromodTarget(st.ht_targets, st.n_ht_targets, st.cells[19].soma);
    for (uint32_t n = 4; n <= 9; ++n) addNeuromodTarget(st.ht_targets, st.n_ht_targets, st.cells[n].soma);
    st.da_mM = kDaRef_mM;
    st.ht_mM = kHtRef_mM;
    for (uint32_t k = 0; k < st.n_da_targets; ++k) e.cold()[st.da_targets[k]].neurotransmitter[NT_DOPAMINE] = st.da_mM;
    for (uint32_t k = 0; k < st.n_ht_targets; ++k) e.cold()[st.ht_targets[k]].neurotransmitter[NT_SEROTONIN] = st.ht_mM;

    // The Ca buffers equilibrate their bound pool at their first medium-tier call (that pool is
    // created, not drawn from the cytosol): settle that 0.5 ms at rest before the reference.
    while (e.mediumStepCount() == 0u) e.stepFast();
    st.last_slow_step = e.slowStepCount();
    st.total0 = ionTotals(e);
    st.worst_err = 0.0;
    return sp;
}

// ---- Per-tick input --------------------------------------------------------------------------
// Background drive: every neuron receives a Poisson train of brief (kKick_ms) ionic somatic current
// kicks at ~1.4 x its blueprint's 2 ms threshold, the in-vivo-like fluctuating input regime (the
// Stage 1 blueprints enter depolarization block under sustained DC). Near threshold, synaptic
// excitation turns sub-threshold kicks into spikes and inhibition vetoes them. Game features
// modulate the per-neuron kick rates (Hz); the BioRng draws keep the run deterministic.
// One-shot flags are read from their biological holds (armed by stepSync), not from in.flags.
void applyInput(CuratorState& st, const CuratorInput& in) noexcept {
    const double bb = clampValue(std::isfinite(in.brick_break_rate) ? in.brick_break_rate / 10.0 : 0.0, 0.0, 2.0);
    const double res = clamp01(in.resonance_norm), dry = clamp01(in.dry_bounce_pressure);
    const double br = clamp01(in.breach_impulse), sk = clamp01(in.skill_shot_impulse), gap = clamp01(in.record_gap_norm);
    const double stage = static_cast<double>((std::min)(in.stage_index, 10u)) / 10.0;
    const bool reward = st.flag_hold_ms[0] > 0.0, punish = st.flag_hold_ms[1] > 0.0;
    const bool cleared = st.flag_hold_ms[2] > 0.0, lost = st.flag_hold_ms[3] > 0.0;
    const double streak_ramp = clamp01((res - kVtaStreakResX4) / (1.0 - kVtaStreakResX4));
    const double streak_hz = res >= kVtaStreakResMin ? kVtaStreakX4_hz + (kVtaStreakX8_hz - kVtaStreakX4_hz) * streak_ramp : 0.0;

    std::array<double, kN> hz{};
    for (uint32_t n = 0; n < kN; ++n) hz[n] = kCuratorCells[n].base_hz;
    hz[0] += 6.0 * bb;                          // Flow_Tempo: brick breaking rate
    hz[1] += 8.0 * dry + 5.0 * res;             // Flow_Pressure
    hz[3] += 6.0 * dry;                         // Flow_Adaptive (TRN)
    hz[9] += 8.0 * gap;                         // Assoc_Memory: distance to the record
    hz[10] += 24.0 * sk + 4.0 * res;            // SkillShot column
    hz[11] += 10.0 * res + 4.0 * bb;            // RedTarget column
    hz[12] += 14.0 * br + 5.0 * dry;            // Defense column
    hz[13] += 6.0 * gap + 5.0 * stage;          // Stage escalators
    hz[14] += 6.0 * gap + 5.0 * stage;
    const double vta = 8.0 * sk + streak_hz + (reward ? kVtaReward_hz : 0.0);
    hz[16] = (std::max)(0.0, hz[16] + vta - (punish ? 3.5 : 0.0));   // reward burst / punishment pause
    hz[17] = (std::max)(0.0, hz[17] + vta - (punish ? 3.5 : 0.0));
    hz[18] += 4.0 * res + (cleared ? 8.0 : 0.0);
    hz[19] += 4.0 * res + (cleared ? 8.0 : 0.0);
    const double lc = 12.0 * br + 8.0 * sk + (lost ? 16.0 : 0.0);
    hz[20] += lc;
    hz[21] += lc;
    const double dt_s = st.engine.dtFast() * 1e-3;
    for (uint32_t n = 0; n < kN; ++n) st.kick_p[n] = clampValue(hz[n] * dt_s, 0.0, 1.0);
}

// One fast step of the background drive: a running kick counts down, else a new one may start.
void driveStep(CuratorState& st, uint32_t kick_steps) noexcept {
    BioEngine& e = st.engine;
    for (uint32_t n = 0; n < kN; ++n) {
        if (st.kick_left[n] > 0u) {
            if (--st.kick_left[n] == 0u) e.setConstantCurrent(st.cells[n].soma, 0.0);
            continue;
        }
        if (e.rng().nextUniform01() < st.kick_p[n]) {
            st.kick_left[n] = kick_steps;
            e.setConstantCurrent(st.cells[n].soma, kCuratorCells[n].kick_pA);
        }
    }
}

// After every engine slow step: volume dopamine / serotonin / noradrenaline from the pair spikes.
void onSlowStep(CuratorState& st, double dt_slow) noexcept {
    BioEngine& e = st.engine;
    const double vta = static_cast<double>(st.slow_spikes[16] + st.slow_spikes[17]);
    const double drn = static_cast<double>(st.slow_spikes[18] + st.slow_spikes[19]);
    const double lc = static_cast<double>(st.slow_spikes[20] + st.slow_spikes[21]);
    for (uint32_t& c : st.slow_spikes) c = 0u;
    st.da_mM = st.da_mM * bioExp(-dt_slow / kTauDa_ms) + kDaPerSpike_mM * vta;
    st.ht_mM = st.ht_mM * bioExp(-dt_slow / kTauHt_ms) + kHtPerSpike_mM * drn;
    const double lc_rate = lc * 1000.0 / dt_slow * 0.5;
    st.ne_level = rushLarsen(st.ne_level, clamp01(lc_rate / kLcRateRef_hz), dt_slow, kTauNe_ms);
    for (uint32_t k = 0; k < st.n_da_targets; ++k) e.cold()[st.da_targets[k]].neurotransmitter[NT_DOPAMINE] = st.da_mM;
    for (uint32_t k = 0; k < st.n_ht_targets; ++k) e.cold()[st.ht_targets[k]].neurotransmitter[NT_SEROTONIN] = st.ht_mM;
}

// Window readout of one neuron: spike count and the bit mask of its active 5 ms bins.
uint32_t windowCount(const CuratorState& st, uint32_t n) noexcept {
    uint32_t c = 0;
    for (const uint8_t v : st.win_bin_spikes[n]) c += v;
    return c;
}

uint64_t windowMask(const CuratorState& st, uint32_t n) noexcept {
    uint64_t m = 0;
    for (uint32_t i = 0; i < detail::kReadoutBins; ++i) {
        if (st.win_bin_spikes[n][i] != 0u) m |= uint64_t{1} << i;
    }
    return m;
}

// total_spikes: the somatic spikes of this call. Every other spike readout is taken from the
// rolling 200 ms window, so a 25 ms call sees the same evidence as a 200 ms one.
// Runs `steps` fast steps with the current kick rates: background drive, spike detection into the
// per-call counters and the readout window, and the slow-step neuromodulation.
void runFastSteps(CuratorState& st, uint64_t steps, uint32_t kick_steps, double& tick_err) noexcept {
    BioEngine& e = st.engine;
    PlasticitySoA& P = e.plasticity();
    const SegmentHotSoA& H = e.hot();
    const double dt = e.dtFast();
    for (uint64_t k = 0; k < steps; ++k) {
        // Readout window: a full head bin hands over to the oldest one (cleared) before the step.
        if (st.win_bin_elapsed_ms >= detail::kReadoutBin_ms - 1e-9) {
            st.win_head = (st.win_head + 1u) % detail::kReadoutBins;
            for (auto& bins : st.win_bin_spikes) bins[st.win_head] = 0u;
            st.win_bin_elapsed_ms = (std::max)(0.0, st.win_bin_elapsed_ms - detail::kReadoutBin_ms);
        }
        driveStep(st, kick_steps);
        e.stepFast();
        for (uint32_t n = 0; n < kN; ++n) {
            const double v = H.V_m[st.cells[n].soma];
            if (st.above[n] != 0u) {
                if (v < kSpikeOff_mV) st.above[n] = 0u;   // re-armed below the hysteresis level
                continue;
            }
            if (v > kSpikeOn_mV) {
                st.above[n] = 1u;
                ++st.tick_spikes[n];
                ++st.slow_spikes[n];
                ++P.spike_window[n];
                uint8_t& bin = st.win_bin_spikes[n][st.win_head];
                if (bin < 0xFFu) ++bin;
            }
        }
        st.win_bin_elapsed_ms += dt;
        st.win_total_ms = (std::min)(kCuratorTick_ms, st.win_total_ms + dt);
        if (e.slowStepCount() != st.last_slow_step) {
            st.last_slow_step = e.slowStepCount();
            onSlowStep(st, static_cast<double>(e.slowRatio()) * dt);
            tick_err = (std::max)(tick_err, conservationError(st));
        }
    }
}

// Fast steps until the earliest armed flag hold expires (at least one), capped at `left`.
uint64_t stepsToHoldExpiry(const CuratorState& st, double dt, uint64_t left) noexcept {
    uint64_t chunk = left;
    for (const double h : st.flag_hold_ms) {
        if (h > 0.0) chunk = (std::min)(chunk, static_cast<uint64_t>((std::max)(1LL, std::llround(h / dt))));
    }
    return chunk;
}

CuratorStepResult makeResult(CuratorState& st, double tick_err) noexcept {
    CuratorStepResult r;
    std::array<uint32_t, kN> win{};
    std::array<uint64_t, kN> mask{};
    uint32_t win_total = 0;
    for (uint32_t n = 0; n < kN; ++n) {
        r.total_spikes += st.tick_spikes[n];
        win[n] = windowCount(st, n);
        mask[n] = windowMask(st, n);
        win_total += win[n];
    }
    const double win_dur_s = st.win_total_ms * 1e-3;
    r.mean_firing_rate_hz = win_dur_s > 0.0 ? static_cast<double>(win_total) / (static_cast<double>(kN) * win_dur_s) : 0.0;
    // Pair synchrony: coincident bins over the geometric mean of the active bins, pooled.
    double coinc = 0.0, norm = 0.0;
    for (const auto& pr : kSyncPairs) {
        const uint64_t a = mask[pr[0]], b = mask[pr[1]];
        coinc += static_cast<double>(popcount64(a & b));
        norm += std::sqrt(static_cast<double>(popcount64(a)) * static_cast<double>(popcount64(b)));
    }
    r.synchrony_index = norm > 0.0 ? clamp01(coinc / norm) : 0.0;
    st.worst_err = (std::max)(st.worst_err, tick_err);
    r.max_conservation_err = st.worst_err;

    // Neuromodulator levels.
    r.da_level = st.da_mM / (st.da_mM + kDaRef_mM);
    r.serotonin_level = st.ht_mM / (st.ht_mM + kHtRef_mM);
    r.ne_level = st.ne_level;
    double ecb = 0.0;
    for (uint32_t k = 0; k < st.n_ecb_segments; ++k) ecb += st.engine.cold()[st.ecb_segments[k]].neurotransmitter[NT_ENDOCANNABINOID];
    ecb = st.n_ecb_segments > 0 ? ecb / static_cast<double>(st.n_ecb_segments) : 0.0;
    r.ecb_level = ecb / (ecb + kEcbRef_mM);
    const double lv[4] = {r.da_level, r.serotonin_level, r.ne_level, r.ecb_level};
    int best = -1;
    double best_v = kDominantMin;
    for (int i = 0; i < 4; ++i) {
        if (lv[i] > best_v) {
            best_v = lv[i];
            best = i;
        }
    }
    r.dominant_modulator = best < 0 ? Neuromodulator::None : static_cast<Neuromodulator>(best + 1);

    // Striatal vote (paired D1 Go vs paired D2 NoGo).
    const uint32_t d1 = win[4] + win[5], d2 = win[6] + win[7];
    r.protocol_vote = d1 > d2 + 1u ? ProtocolVote::Escalate : (d2 > d1 + 1u ? ProtocolVote::Stabilize : ProtocolVote::Neutral);
    // Tactical selection (L5 columns): Defense or silence -> Hold.
    const uint32_t c_skill = win[10], c_red = win[11], c_def = win[12];
    r.robot_tactic = RobotTactic::Hold;
    if (c_skill > c_red && c_skill > c_def) r.robot_tactic = RobotTactic::SkillShot;
    if (c_red > c_skill && c_red > c_def) r.robot_tactic = RobotTactic::RedPriority;
    const double esc = static_cast<double>(win[13] + win[14]);
    r.stage_pressure_bias = clampValue((esc - static_cast<double>(d2)) / (esc + static_cast<double>(d2) + 2.0), -1.0, 1.0);
    // Phasic salience: both LC_Salience cells burst together.
    const double lc_rate = win_dur_s > 0.0 ? static_cast<double>(win[20] + win[21]) * 0.5 / win_dur_s : 0.0;
    const uint64_t la = mask[20], lb = mask[21];
    const double lsync = (popcount64(la) > 0u && popcount64(lb) > 0u)
                             ? static_cast<double>(popcount64(la & lb)) /
                                   std::sqrt(static_cast<double>(popcount64(la)) * static_cast<double>(popcount64(lb)))
                             : 0.0;
    r.trigger_slowmo_salience = lc_rate >= 8.0 && win[20] >= 2u && win[21] >= 2u && lsync >= 0.3;
    return r;
}

// ---- Serialization helpers ---------------------------------------------------------------------
void writeResult(detail::SnapWriter& w, const CuratorStepResult& r) {
    w.u32(r.total_spikes);
    w.f64(r.mean_firing_rate_hz);
    w.f64(r.synchrony_index);
    w.f64(r.max_conservation_err);
    w.u8(static_cast<uint8_t>(r.dominant_modulator));
    w.u8(static_cast<uint8_t>(r.protocol_vote));
    w.u8(static_cast<uint8_t>(r.robot_tactic));
    w.f64(r.stage_pressure_bias);
    w.u8(r.trigger_slowmo_salience ? 1u : 0u);
    w.f64(r.da_level);
    w.f64(r.serotonin_level);
    w.f64(r.ecb_level);
    w.f64(r.ne_level);
}

bool readResult(detail::SnapReader& rd, CuratorStepResult& r) {
    uint8_t dm = 0, pv = 0, rt = 0, tr = 0;
    const bool ok = rd.u32(r.total_spikes) && rd.f64(r.mean_firing_rate_hz) && rd.f64(r.synchrony_index) &&
                    rd.f64(r.max_conservation_err) && rd.u8(dm) && rd.u8(pv) && rd.u8(rt) && rd.f64(r.stage_pressure_bias) &&
                    rd.u8(tr) && rd.f64(r.da_level) && rd.f64(r.serotonin_level) && rd.f64(r.ecb_level) && rd.f64(r.ne_level);
    if (!ok || dm > 4u || pv > 2u || rt > 2u || tr > 1u) return false;
    r.dominant_modulator = static_cast<Neuromodulator>(dm);
    r.protocol_vote = static_cast<ProtocolVote>(pv);
    r.robot_tactic = static_cast<RobotTactic>(rt);
    r.trigger_slowmo_salience = tr != 0u;
    return true;
}

void writeCuratorBlock(const CuratorState& st, std::vector<uint8_t>& out) {
    detail::SnapWriter w(out);
    w.u32(kCuratorBlockMagic);
    w.u64(st.seed);
    w.u64(st.ticks);
    w.u64(st.consolidations);
    w.u64(st.last_slow_step);
    w.u32(st.n_free_exc);
    w.u32s(st.free_exc.data(), st.n_free_exc);
    w.u32(st.n_free_inh);
    w.u32s(st.free_inh.data(), st.n_free_inh);
    w.u8s(st.above.data(), kN);
    w.u32s(st.kick_left.data(), kN);
    w.f64s(st.kick_p.data(), kN);
    w.u32s(st.slow_spikes.data(), kN);
    w.f64(st.da_mM);
    w.f64(st.ht_mM);
    w.f64(st.ne_level);
    w.f64s(st.total0.data(), 4);
    w.f64(st.worst_err);
    writeResult(w, st.last);
    // "CRW1" tail (still .bion v15: the block is opaque to the codec, schema hash unchanged).
    w.u32(kCuratorWinMagic);
    w.f64s(st.flag_hold_ms.data(), detail::kFlagHoldSlots);
    w.u32(st.win_head);
    w.f64(st.win_bin_elapsed_ms);
    w.f64(st.win_total_ms);
    for (const auto& bins : st.win_bin_spikes) w.u8s(bins.data(), detail::kReadoutBins);
}

// The optional "CRW1" tail. Absent (block ends right after the result): a v1.5.0 image, whose
// flag holds and readout window stay zero-initialized. Present: every field is range-checked.
bool readCuratorWindow(CuratorState& st, detail::SnapReader& rd) {
    if (rd.atEnd()) return true;
    uint32_t magic = 0, head = 0;
    double elapsed = 0.0, total = 0.0;
    std::array<double, detail::kFlagHoldSlots> hold{};
    // The head bin may exceed 5 ms by less than one fast step (it advances before the next step); bound
    // it by the largest step BioEngine::setDtFast accepts, so a state saved at any dtFast loads back.
    // The head bin never holds more time than the whole window.
    const double max_elapsed = detail::kReadoutBin_ms + kMaxDtFast_ms;
    if (!rd.u32(magic) || magic != kCuratorWinMagic || !rd.f64sIn(hold.data(), hold.size(), 0.0, kCuratorFlagHold_ms) ||
        !rd.u32(head) || head >= detail::kReadoutBins || !rd.f64(elapsed) || !(elapsed >= 0.0 && elapsed <= max_elapsed) ||
        !rd.f64(total) || !(total >= 0.0 && total <= kCuratorTick_ms) || elapsed > total + 1e-9) {
        return false;
    }
    std::array<std::array<uint8_t, detail::kReadoutBins>, kN> bins{};
    for (auto& b : bins) {
        if (!rd.u8s(b.data(), detail::kReadoutBins, 0xFFu)) return false;
    }
    if (!rd.atEnd()) return false;
    st.flag_hold_ms = hold;
    st.win_head = head;
    st.win_bin_elapsed_ms = elapsed;
    st.win_total_ms = total;
    st.win_bin_spikes = bins;
    return true;
}

// Reads the curator block into `st` (a freshly built preset whose engine snapshot was restored).
bool readCuratorBlock(CuratorState& st, const uint8_t* p, std::size_t n) {
    detail::SnapReader rd(p, n, true);
    uint32_t magic = 0;
    uint64_t seed = 0, ticks = 0, cons = 0, last_slow = 0;
    if (!rd.u32(magic) || magic != kCuratorBlockMagic || !rd.u64(seed) || !rd.u64(ticks) || !rd.u64(cons) ||
        !rd.u64(last_slow)) {
        return false;
    }
    const SynapseHotCSR& S = st.engine.synapses();
    std::array<uint8_t, kCuratorMaxSynapses> seen{};
    auto readList = [&](std::array<uint32_t, kCuratorMaxSynapses>& list, uint32_t& count, bool inhibitory) {
        uint32_t c = 0;
        if (!rd.u32(c) || c > kCuratorMaxSynapses) return false;
        if (!rd.u32s(list.data(), c, kCuratorMaxSynapses, false)) return false;
        for (uint32_t k = 0; k < c; ++k) {
            const uint32_t s = list[k];
            // Each free slot appears once, is disabled and keeps its Dale class.
            if (seen[s] != 0u || S.syn_enabled[s] != 0u || (S.nt[s] == NT_GABA) != inhibitory) return false;
            seen[s] = 1u;
        }
        count = c;
        return true;
    };
    if (!readList(st.free_exc, st.n_free_exc, false) || !readList(st.free_inh, st.n_free_inh, true)) return false;
    if (st.engine.enabledSynapseCount() + st.n_free_exc + st.n_free_inh != kCuratorMaxSynapses) return false;
    if (!rd.u8s(st.above.data(), kN, 1u) || !rd.u32s(st.kick_left.data(), kN, 0xFFFFFFFFu, false) ||
        !rd.f64sIn(st.kick_p.data(), kN, 0.0, 1.0) || !rd.u32s(st.slow_spikes.data(), kN, 0xFFFFFFFFu, false) ||
        !rd.f64(st.da_mM) || !rd.f64(st.ht_mM) || !rd.f64(st.ne_level) || !rd.f64s(st.total0.data(), 4) ||
        !rd.f64(st.worst_err) || !readResult(rd, st.last) || !readCuratorWindow(st, rd)) {
        return false;
    }
    if (st.da_mM < 0.0 || st.ht_mM < 0.0 || last_slow != st.engine.slowStepCount()) return false;
    st.seed = seed;
    st.ticks = ticks;
    st.consolidations = cons;
    st.last_slow_step = last_slow;
    return true;
}

// v14 migration: applies a v14 document of the Curator topology onto a fresh preset.
bool migrateV14(CuratorState& st, const Bion::BionDocument& doc) {
    BioEngine& e = st.engine;
    if (doc.neurons.size() != kN || doc.segments.size() != kCuratorSegments || doc.synapses.size() != kCuratorMaxSynapses) {
        return false;
    }
    const ModifierPoolCSR& M = e.modifiers();
    for (uint32_t n = 0; n < kN; ++n) {
        if (doc.neurons[n].type != static_cast<uint8_t>(kCuratorCells[n].type) || doc.neurons[n].soma_index != st.cells[n].soma) {
            return false;
        }
    }
    // Segments: state of the unbound (cell) modifiers in per-segment order; types must match.
    for (uint32_t g = 0; g < kCuratorSegments; ++g) {
        const Bion::SegmentRecord& r = doc.segments[g];
        if (r.segment_type != e.cold()[g].segment_type) return false;
        std::size_t k = 0;
        for (uint32_t q = e.hot().mod_begin[g]; q < e.hot().mod_end[g]; ++q) {
            const uint32_t j = M.seg_index[q];
            if (M.synapse[j] != kInvalidIndex) continue;
            if (k >= r.modifiers.size() || r.modifiers[k].type != M.type[j]) return false;
            ++k;
        }
        if (k != r.modifiers.size()) return false;
    }
    // Synapses: bindings, classes and receptor lists.
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        const Bion::SynapseRecord& r = doc.synapses[s];
        const bool inh = e.synapses().nt[s] == NT_GABA;
        if (r.type != SYNAPSE_TYPE_CHEMICAL || r.post_receptors.size() != (inh ? 1u : 2u)) return false;
        if (!(r.delay >= 0.0f) || static_cast<double>(r.delay) > kMaxDelay_ms || !(r.weight >= 0.0f)) return false;
        const int64_t ticks = static_cast<int64_t>(std::llround(static_cast<double>(r.delay) / e.dtFast()));
        if (ticks < 0 || ticks >= static_cast<int64_t>(e.delayWheel().slots())) return false;
        // Dale's law: a live synapse keeps the transmitter class of its presynaptic neuron.
        if (r.refractory == kSlotFreeMarker) continue;
        if (r.pre_segment >= kCuratorSegments || r.post_segment >= kCuratorSegments) return false;
        if (isInhibitoryCell(e.cold()[r.pre_segment].neuron_id) != inh) return false;
    }

    // Apply segments.
    for (uint32_t g = 0; g < kCuratorSegments; ++g) {
        const Bion::SegmentRecord& r = doc.segments[g];
        e.hot().V_m[g] = r.V_m;
        for (int ion = 0; ion < kIonCount; ++ion) {
            e.hot().intra(g, ion) = r.intra_ions[static_cast<std::size_t>(ion)];
            e.hot().extra(g, ion) = r.extra_ions[static_cast<std::size_t>(ion)];
        }
        SegmentCold& c = e.cold()[g];
        c.ATP_level = clampValue(static_cast<double>(r.ATP_level), kAtpMin_mM, kAtpMax_mM);
        c.ER_Ca2 = static_cast<double>(r.ER_Ca2);
        c.transcription_signal = static_cast<double>(r.transcription_signal);
        for (std::size_t i = 0; i < static_cast<std::size_t>(kNtCount); ++i) {
            c.intra_nt[i] = static_cast<double>(r.intra_nt[i]);
            c.neurotransmitter[i] = static_cast<double>(r.neurotransmitter[i]);
        }
        std::size_t k = 0;
        for (uint32_t q = e.hot().mod_begin[g]; q < e.hot().mod_end[g]; ++q) {
            const uint32_t j = M.seg_index[q];
            if (M.synapse[j] != kInvalidIndex) continue;
            double* stt = e.modifiers().stateOf(j);
            for (int v = 0; v < kMaxStateVars; ++v) stt[v] = r.modifiers[k].state[static_cast<std::size_t>(v)];
            ++k;
        }
    }
    // Apply synapses: rebind where the slot moved, then the dynamic state and the pool flags.
    SynapseHotCSR& S = e.synapses();
    PlasticitySoA& P = e.plasticity();
    st.n_free_exc = 0;
    st.n_free_inh = 0;
    for (uint32_t s = kCuratorMaxSynapses; s-- > 0;) {
        const Bion::SynapseRecord& r = doc.synapses[s];
        const bool live = r.refractory != kSlotFreeMarker;
        const bool inh = S.nt[s] == NT_GABA;
        const bool moved = r.pre_segment != S.pre_seg[s] || r.post_segment != S.post_seg[s];
        if (moved && !e.rebindSynapse(s, r.pre_segment, r.post_segment, static_cast<double>(r.weight),
                                      static_cast<double>(r.delay))) {
            return false;
        }
        if (!moved) {
            // Same endpoints: keep the v14 axonal delay (validated above; the fresh preset has no
            // transmitter in flight, so the delay wheel needs no rescheduling).
            S.delay_ms[s] = static_cast<double>(r.delay);
            S.delay_ticks[s] = static_cast<int64_t>(std::llround(S.delay_ms[s] / e.dtFast()));
        }
        S.weight[s] = static_cast<double>(r.weight);
        S.RRP[s] = clampValue(static_cast<double>(r.RRP), 0.0, S.RRP_max[s]);
        S.spine_Ca[s] = (std::max)(0.0, static_cast<double>(r.spine_Ca));
        S.spine_camkii[s] = static_cast<double>(r.spine_camkii);
        S.spine_calcineurin[s] = static_cast<double>(r.spine_calcineurin);
        S.cleft_nt[s] = (std::max)(0.0, static_cast<double>(r.cleft_neurotransmitter[S.nt[s]]));
        S.bouton_Ca[s] = (std::max)(0.0, static_cast<double>(r.bouton_Ca));
        S.release_scale[s] = clampValue(static_cast<double>(r.release_probability), Plasticity::kReleaseScaleMin, 1.0);
        std::size_t k = 0;
        for (std::size_t j = 0; j < M.count && k < r.post_receptors.size(); ++j) {
            if (M.synapse[j] != s) continue;
            if (r.post_receptors[k].type != M.type[j]) return false;
            double* stt = e.modifiers().stateOf(j);
            for (int v = 0; v < kMaxStateVars; ++v) stt[v] = r.post_receptors[k].state[static_cast<std::size_t>(v)];
            ++k;
        }
        S.syn_enabled[s] = live ? 1u : 0u;
        const uint32_t pre_n = e.cold()[S.pre_seg[s]].neuron_id, post_n = e.cold()[S.post_seg[s]].neuron_id;
        if (live) {
            bool ecb_post = false;
            for (uint32_t q = 0; q < st.n_ecb_segments; ++q) ecb_post = ecb_post || st.ecb_segments[q] == S.post_seg[s];
            P.flags[s] = slotFlags(pre_n, post_n, s < kCuratorInitialSynapses && presetLock(pre_n, post_n), ecb_post);
            P.w_init[s] = P.w_late[s] = S.weight[s];
            P.dw_early[s] = 0.0;
        } else {
            P.flags[s] = inh ? kInhibitoryFlags : uint8_t{0};
            P.w_init[s] = P.w_late[s] = P.dw_early[s] = 0.0;
            if (inh) {
                st.free_inh[st.n_free_inh++] = s;
            } else {
                st.free_exc[st.n_free_exc++] = s;
            }
        }
    }
    e.setSynapseEnabled(kCuratorMaxSynapses - 1u, S.syn_enabled[kCuratorMaxSynapses - 1u] != 0u);   // gather CSR
    if (e.hasNonFinite()) return false;
    st.total0 = ionTotals(e);
    st.worst_err = 0.0;
    return true;
}

} // namespace

// =============================================================================================
// BioCuratorBrain
// =============================================================================================
BioCuratorBrain::BioCuratorBrain(uint64_t seed) { reset(seed); }

BioCuratorBrain::~BioCuratorBrain() = default;

void BioCuratorBrain::reset(uint64_t seed) {
    std::unique_ptr<CuratorState> fresh = buildPreset(seed);
    if (fresh) st_ = std::move(fresh);
}

const BioEngine& BioCuratorBrain::engine() const noexcept { return st_->engine; }
BioEngine& BioCuratorBrain::engine() noexcept { return st_->engine; }
uint64_t BioCuratorBrain::seed() const noexcept { return st_->seed; }
uint64_t BioCuratorBrain::tickCount() const noexcept { return st_->ticks; }
std::size_t BioCuratorBrain::activeSynapses() const noexcept { return st_->engine.enabledSynapseCount(); }
uint32_t BioCuratorBrain::freeExcitatorySlots() const noexcept { return st_->n_free_exc; }
uint32_t BioCuratorBrain::freeInhibitorySlots() const noexcept { return st_->n_free_inh; }
uint32_t BioCuratorBrain::somaSegment(uint32_t n) const noexcept { return n < kN ? st_->cells[n].soma : kInvalidIndex; }
uint32_t BioCuratorBrain::preSegment(uint32_t n) const noexcept { return n < kN ? st_->pre_seg[n] : kInvalidIndex; }
uint32_t BioCuratorBrain::postSegment(uint32_t n) const noexcept { return n < kN ? st_->post_seg[n] : kInvalidIndex; }
CuratorModule BioCuratorBrain::moduleOf(uint32_t n) const noexcept {
    return n < kN ? kCuratorCells[n].module : CuratorModule::Neuromod;
}
bool BioCuratorBrain::isInhibitory(uint32_t n) const noexcept { return isInhibitoryCell(n); }
double BioCuratorBrain::pCreb(uint32_t n) const noexcept {
    return n < kN ? st_->engine.cold()[st_->cells[n].soma].transcription_signal : 0.0;
}
uint32_t BioCuratorBrain::lastTickSpikes(uint32_t n) const noexcept { return n < kN ? st_->tick_spikes[n] : 0u; }
uint32_t BioCuratorBrain::windowSpikes(uint32_t n) const noexcept { return n < kN ? windowCount(*st_, n) : 0u; }
double BioCuratorBrain::readoutWindowMs() const noexcept { return st_->win_total_ms; }
double BioCuratorBrain::flagHoldMs(uint32_t bit) const noexcept {
    return bit < detail::kFlagHoldSlots ? st_->flag_hold_ms[bit] : 0.0;
}
double BioCuratorBrain::worstConservationError() const noexcept { return st_->worst_err; }
double BioCuratorBrain::conservationErrorNow() const noexcept { return conservationError(*st_); }
double BioCuratorBrain::effectiveWeight(uint32_t s) const noexcept {
    const PlasticitySoA& P = st_->engine.plasticity();
    if (s >= P.syn_count || st_->engine.synapses().syn_enabled[s] == 0u) return 0.0;
    return clampValue(P.w_late[s] + P.dw_early[s], Plasticity::kWMin, Plasticity::kWMax);
}

const char* curatorNeuronName(uint32_t neuron) noexcept {
    return neuron < kN ? kCuratorCells[neuron].name : "unknown";
}

CuratorStepResult BioCuratorBrain::stepSync(double bio_duration_ms, const CuratorInput& in, double dt_fast_ms) {
    CuratorState& st = *st_;
    BioEngine& e = st.engine;
    if (std::isfinite(dt_fast_ms) && dt_fast_ms > 0.0 && dt_fast_ms != e.dtFast()) e.setDtFast(dt_fast_ms);
    const double dur = (std::isfinite(bio_duration_ms) && bio_duration_ms > 0.0) ? bio_duration_ms : 0.0;
    // A one-shot flag (re)arms its 200 ms biological hold; applyInput() reads the holds.
    for (std::size_t b = 0; b < detail::kFlagHoldSlots; ++b) {
        if ((static_cast<uint32_t>(in.flags) & (1u << b)) != 0u) st.flag_hold_ms[b] = kCuratorFlagHold_ms;
    }
    applyInput(st, in);

    const double dt = e.dtFast();
    const uint64_t steps = static_cast<uint64_t>(std::llround(dur / dt));
    for (uint32_t n = 0; n < kN; ++n) st.tick_spikes[n] = 0u;
    double tick_err = 0.0;
    const uint32_t kick_steps = static_cast<uint32_t>((std::max)(1LL, std::llround(kKick_ms / dt)));
    // The holds drain by the biological time actually stepped (a call too short for one step keeps
    // them). A hold that runs out inside the call splits it there: the rest runs with that flag off,
    // exactly as the next, shorter call would (25 ms -> 200 ms recovery, calls over 200 ms).
    uint64_t done = 0;
    while (done < steps) {
        const uint64_t chunk = stepsToHoldExpiry(st, dt, steps - done);
        runFastSteps(st, chunk, kick_steps, tick_err);
        done += chunk;
        const double stepped = static_cast<double>(chunk) * dt;
        bool expired = false;
        for (double& h : st.flag_hold_ms) {
            if (h <= 0.0) continue;
            h -= stepped;
            if (h < 0.5 * dt) {
                h = 0.0;
                expired = true;
            }
        }
        if (expired && done < steps) applyInput(st, in);
    }
    tick_err = (std::max)(tick_err, conservationError(st));
    st.last = makeResult(st, tick_err);
    ++st.ticks;
    return st.last;
}

ConsolidationStats BioCuratorBrain::consolidateStep(double bio_duration_ms) {
    CuratorState& st = *st_;
    BioEngine& e = st.engine;
    SynapseHotCSR& S = e.synapses();
    PlasticitySoA& P = e.plasticity();
    const std::vector<SegmentCold>& cold = e.cold();
    const double dur = (std::isfinite(bio_duration_ms) && bio_duration_ms > 0.0) ? bio_duration_ms : 0.0;
    const double early_decay = bioExp(-dur / Plasticity::kTauEarlyDecay_ms);
    const double tag_decay = bioExp(-dur / Plasticity::kTauTag_ms);
    ConsolidationStats stats;

    // 1. Synaptic tagging and capture, early-phase decay, weakness bookkeeping and pruning.
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        if (S.syn_enabled[s] == 0u || (P.flags[s] & SYN_FLAG_PLASTIC) == 0u) continue;
        const uint32_t post_n = cold[S.post_seg[s]].neuron_id;
        const double pcreb = post_n < kN ? cold[st.cells[post_n].soma].transcription_signal : 0.0;
        const bool tagged = S.syn_tag[s] >= 0.5;
        if (tagged && pcreb >= Plasticity::kThetaCreb) {
            const double move = Plasticity::kAlphaCapture * P.dw_early[s];
            P.w_late[s] = clampValue(P.w_late[s] + move, Plasticity::kWMin, Plasticity::kWMax);
            P.dw_early[s] -= move;
            S.syn_tag[s] = 0.0;   // captured: the tag is consumed
            ++stats.captured_synapses;
        }
        if (!tagged) P.dw_early[s] *= early_decay;   // untagged early phase fades (tagged waits for pCREB)
        S.syn_tag[s] *= tag_decay;
        S.weight[s] = clampValue(P.w_late[s] + P.dw_early[s], Plasticity::kWMin, Plasticity::kWMax);
        const bool locked = (P.flags[s] & SYN_FLAG_STRUCTURAL_LOCK) != 0u;
        if (!locked && P.w_late[s] < Plasticity::kPruneFraction * P.w_init[s]) {
            if (P.weak_rounds[s] < 0xFFu) ++P.weak_rounds[s];
        } else {
            P.weak_rounds[s] = 0u;
        }
        if (locked || P.weak_rounds[s] < Plasticity::kPruneRounds) continue;
        // Prune: exact Ca2+ return, slot reset, back to its Dale-class free list.
        if (!e.retireSynapse(s)) continue;
        const bool inh = S.nt[s] == NT_GABA;
        S.weight[s] = 0.0;
        S.release_scale[s] = 1.0;
        P.w_init[s] = P.w_late[s] = P.dw_early[s] = P.ecb_ltd[s] = 0.0;
        P.weak_rounds[s] = 0u;
        P.flags[s] = inh ? kInhibitoryFlags : uint8_t{0};
        if (inh) {
            st.free_inh[st.n_free_inh++] = s;
        } else {
            st.free_exc[st.n_free_exc++] = s;
        }
        ++stats.pruned_synapses;
    }

    // 2. Sprouting on allowed module pairs with strong coactivity and pCREB in the target cell.
    std::array<double, kN * kN>& score = st.sprout_score;
    for (uint32_t a = 0; a < kN; ++a) {
        for (uint32_t b = 0; b < kN; ++b) {
            double& sc = score[a * kN + b];
            sc = 0.0;
            if (a == b || !detail::curatorSproutAllowed(kCuratorCells[a].module, kCuratorCells[b].module)) continue;
            const double co = P.coact[a * kN + b];
            if (!(co > Plasticity::kThetaForm)) continue;
            if (cold[st.cells[b].soma].transcription_signal < Plasticity::kThetaCreb) continue;
            if ((isInhibitoryCell(a) ? st.n_free_inh : st.n_free_exc) == 0u) continue;
            uint32_t contacts = 0;
            for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
                if (S.syn_enabled[s] != 0u && S.pre_seg[s] == st.pre_seg[a] && S.post_seg[s] == st.post_seg[b]) ++contacts;
            }
            if (contacts >= detail::kMaxContactsPerPair) continue;
            sc = co;
        }
    }
    for (uint32_t round = 0; round < detail::kMaxSproutsPerConsolidation; ++round) {
        uint32_t best = kInvalidIndex;
        double best_v = 0.0;
        for (uint32_t k = 0; k < kN * kN; ++k) {
            if (score[k] > best_v) {
                best_v = score[k];
                best = k;
            }
        }
        if (best == kInvalidIndex) break;
        score[best] = 0.0;
        const uint32_t a = best / kCuratorNeurons, b = best % kCuratorNeurons;
        const bool inh = isInhibitoryCell(a);
        uint32_t& nfree = inh ? st.n_free_inh : st.n_free_exc;
        if (nfree == 0u) continue;
        const uint32_t s = (inh ? st.free_inh : st.free_exc)[nfree - 1u];
        const double w = inh ? kSproutWeightInh : kSproutWeightExc;
        if (!e.rebindSynapse(s, st.pre_seg[a], st.post_seg[b], w, kSproutDelay_ms)) continue;
        if (!e.setSynapseEnabled(s, true)) continue;
        --nfree;
        bool ecb_post = false;
        for (uint32_t q = 0; q < st.n_ecb_segments; ++q) ecb_post = ecb_post || st.ecb_segments[q] == st.post_seg[b];
        P.flags[s] = slotFlags(a, b, false, ecb_post);
        P.w_init[s] = P.w_late[s] = w;
        P.dw_early[s] = P.ecb_ltd[s] = P.glu_integral[s] = 0.0;
        P.weak_rounds[s] = 0u;
        S.release_scale[s] = (P.flags[s] & SYN_FLAG_ECB) != 0u ? Plasticity::kReleaseScaleMax : 1.0;
        P.coact[a * kN + b] = 0.0;   // consumed by this sprout
        ++stats.sprouted_synapses;
    }
    stats.active_synapses = static_cast<uint32_t>(e.enabledSynapseCount());
    ++st.consolidations;
    st.worst_err = (std::max)(st.worst_err, conservationError(st));
    return stats;
}

// ---- Persistence -------------------------------------------------------------------------------
Bion::BionDocument BioCuratorBrain::exportDocument() const {
    const CuratorState& st = *st_;
    const BioEngine& e = st.engine;
    const ModifierPoolCSR& M = e.modifiers();
    const SynapseHotCSR& S = e.synapses();
    Bion::BionDocument d;
    d.version = Bion::kVersion;
    auto modRecord = [&](uint32_t j) {
        Bion::ModifierRecord r;
        r.type = M.type[j];
        r.density = M.density[j];
        for (int k = 0; k < kMaxStateVars; ++k) r.state[static_cast<std::size_t>(k)] = M.stateOf(j)[k];
        r.active_vars = static_cast<uint8_t>(kMaxStateVars);
        return r;
    };
    d.segments.resize(kCuratorSegments);
    for (uint32_t n = 0; n < kN; ++n) {
        const BuiltCell& c = st.cells[n];
        Bion::NeuronRecord nr;
        nr.id = n;
        nr.segment_start = c.soma;
        nr.segment_count = static_cast<uint32_t>(kCuratorCells[n].comps);
        nr.soma_index = c.soma;
        nr.threshold = static_cast<float>(kSpikeOn_mV);
        nr.type = static_cast<uint8_t>(kCuratorCells[n].type);
        d.neurons.push_back(nr);
        const uint32_t axon_parent = c.ais != kInvalidIndex ? c.ais : c.soma;
        const uint32_t edges[3][2] = {{c.soma, c.dendrite}, {c.soma, c.ais}, {axon_parent, c.bouton}};
        for (const auto& ed : edges) {
            if (ed[0] == kInvalidIndex || ed[1] == kInvalidIndex) continue;
            Bion::IntraConnectionRecord cr;
            cr.segment_a = ed[0];
            cr.segment_b = ed[1];
            d.connections.push_back(cr);
            d.segments[ed[0]].intra_connection_ids.push_back(ed[1]);
            d.segments[ed[1]].intra_connection_ids.push_back(ed[0]);
        }
    }
    for (uint32_t g = 0; g < kCuratorSegments; ++g) {
        const SegmentCold& c = e.cold()[g];
        Bion::SegmentRecord& r = d.segments[g];
        r.id = g;
        r.neuron_id = c.neuron_id;
        r.position[0] = static_cast<float>(c.position.x);
        r.position[1] = static_cast<float>(c.position.y);
        r.position[2] = static_cast<float>(c.position.z);
        r.direction[0] = static_cast<float>(c.direction.x);
        r.direction[1] = static_cast<float>(c.direction.y);
        r.direction[2] = static_cast<float>(c.direction.z);
        r.length = static_cast<float>(c.length);
        r.radius = static_cast<float>(c.radius);
        r.V_m = e.V(g);
        for (int ion = 0; ion < kIonCount; ++ion) {
            r.intra_ions[static_cast<std::size_t>(ion)] = e.intra(g, ion);
            r.extra_ions[static_cast<std::size_t>(ion)] = e.extra(g, ion);
        }
        for (std::size_t i = 0; i < static_cast<std::size_t>(kNtCount); ++i) {
            r.intra_nt[i] = static_cast<float>(c.intra_nt[i]);
            r.neurotransmitter[i] = static_cast<float>(c.neurotransmitter[i]);
        }
        for (uint32_t q = e.hot().mod_begin[g]; q < e.hot().mod_end[g]; ++q) {
            const uint32_t j = M.seg_index[q];
            if (M.synapse[j] == kInvalidIndex) r.modifiers.push_back(modRecord(j));
        }
        r.segment_type = c.segment_type;
        r.ATP_level = static_cast<float>(c.ATP_level);
        r.temperature = static_cast<float>(c.temperature);
        r.I_buffer = e.hot().I_buffer[g];
        r.transcription_signal = static_cast<float>(c.transcription_signal);
        r.ER_Ca2 = static_cast<float>(c.ER_Ca2);
    }
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        Bion::SynapseRecord r;
        r.id = s;
        r.pre_segment = S.pre_seg[s];
        r.post_segment = S.post_seg[s];
        r.type = S.type[s];
        const bool live = S.syn_enabled[s] != 0u;
        r.weight = live ? static_cast<float>(S.weight[s]) : 0.0f;
        r.delay = static_cast<float>(S.delay_ms[s]);
        r.pre_area = static_cast<float>(e.hot().area[S.pre_seg[s]]);
        r.post_area = static_cast<float>(e.hot().area[S.post_seg[s]]);
        for (std::size_t j = 0; j < M.count; ++j) {
            if (M.synapse[j] == s) r.post_receptors.push_back(modRecord(static_cast<uint32_t>(j)));
        }
        r.release_probability = static_cast<float>(S.release_scale[s]);
        r.release_amount = static_cast<float>(kVesicleNtAmount_mM);
        r.cleft_neurotransmitter[S.nt[s]] = static_cast<float>(S.cleft_nt[s]);
        r.tau_clearance = static_cast<float>(S.tau_clearance[s]);
        r.refractory = live ? 0u : kSlotFreeMarker;
        r.RRP = static_cast<float>(S.RRP[s]);
        r.RRP_max = static_cast<float>(S.RRP_max[s]);
        r.RRP_recovery = static_cast<float>(S.RRP_recovery[s]);
        r.bouton_Ca = static_cast<float>(S.bouton_Ca[s]);
        r.spine_Ca = static_cast<float>(S.spine_Ca[s]);
        r.spine_camkii = static_cast<float>(S.spine_camkii[s]);
        r.spine_calcineurin = static_cast<float>(S.spine_calcineurin[s]);
        d.synapses.push_back(std::move(r));
    }
    return d;
}

bool BioCuratorBrain::encodeImage(std::vector<uint8_t>& out) const {
    const CuratorState& st = *st_;
    const BioEngine& e = st.engine;
    Bion::BionDocument d = exportDocument();
    d.version = Bion::kVersionV15;
    Bion::BionV15Meta& m = d.v15;
    m.struct_schema_hash = Bion::kV15SchemaHash;
    m.active_synapses = static_cast<uint32_t>(e.enabledSynapseCount());
    m.max_synapses = kCuratorMaxSynapses;
    m.sim_time_ms = e.timeMs();
    m.fast_step_counter = e.fastStepCounter();
    m.medium_steps = e.mediumStepCount();
    m.slow_steps = e.slowStepCount();
    m.rng = e.rngState();
    m.flags = e.forceSmoothingPending() ? Bion::kV15FlagForceSmoothing : 0u;
    // Payload: u64 engine snapshot size | engine snapshot | curator block.
    std::vector<uint8_t>& pl = d.v15_payload;
    pl.assign(8u, 0u);
    e.captureEngineSnapshot(pl);
    Bion::writeU64LE(pl.data(), static_cast<uint64_t>(pl.size() - 8u));
    writeCuratorBlock(st, pl);
    return Bion::encode(d, out) == Bion::Status::Ok;
}

bool BioCuratorBrain::decodeImage(const uint8_t* data, std::size_t size, LoadStatus& status) {
    Bion::BionDocument doc;
    if (Bion::decode(data, size, doc) != Bion::Status::Ok) return false;
    if (doc.version == Bion::kVersionV15) {
        const Bion::BionV15Meta& m = doc.v15;
        const std::vector<uint8_t>& pl = doc.v15_payload;
        if (m.max_synapses != kCuratorMaxSynapses || pl.size() < 8u + 4u + 8u) return false;
        const uint64_t eng = Bion::readU64LE(pl.data());
        if (eng > pl.size() - 8u - 12u) return false;
        // The seed is the first field of the curator block (after its magic).
        const std::size_t blk = static_cast<std::size_t>(8u + eng);
        const uint64_t seed = Bion::readU64LE(pl.data() + blk + 4u);
        std::unique_ptr<CuratorState> fresh = buildPreset(seed);
        if (!fresh) return false;
        BioEngine& e = fresh->engine;
        if (!e.restoreEngineSnapshot(pl.data() + 8u, static_cast<std::size_t>(eng))) return false;
        if (!readCuratorBlock(*fresh, pl.data() + blk, pl.size() - blk)) return false;
        // Meta must agree with the restored engine.
        const bool smooth = (m.flags & Bion::kV15FlagForceSmoothing) != 0u;
        if (m.sim_time_ms != e.timeMs() || m.fast_step_counter != e.fastStepCounter() ||
            m.medium_steps != e.mediumStepCount() || m.slow_steps != e.slowStepCount() || m.rng != e.rngState() ||
            smooth != e.forceSmoothingPending() || m.active_synapses != e.enabledSynapseCount()) {
            return false;
        }
        st_ = std::move(fresh);
        status = LoadStatus::LoadedV15;
        return true;
    }
    std::unique_ptr<CuratorState> fresh = buildPreset(st_ ? st_->seed : kCuratorDefaultSeed);
    if (!fresh || !migrateV14(*fresh, doc)) return false;
    st_ = std::move(fresh);
    status = LoadStatus::MigratedV14;
    return true;
}

bool BioCuratorBrain::saveAtomic(const std::string& path) const {
    std::vector<uint8_t> bytes;
    if (!encodeImage(bytes)) return false;
    return Bion::writeFileAtomic(path, bytes);
}

LoadStatus BioCuratorBrain::loadValidated(const std::string& path, uint64_t fallback_seed) {
    auto tryLoad = [this, fallback_seed](const std::string& p, LoadStatus& how) {
        std::vector<uint8_t> bytes;
        if (!Bion::readFileBytes(p, bytes)) return false;
        const uint64_t keep = st_->seed;
        st_->seed = fallback_seed;   // seed of a migrated (v14) state
        const bool ok = decodeImage(bytes.data(), bytes.size(), how);
        if (!ok) st_->seed = keep;
        return ok;
    };
    LoadStatus how = LoadStatus::ResetToDefault;
    if (tryLoad(path, how)) return how;
    // Quarantine the invalid primary as <path>.corrupt.
    if (Bion::fileExists(path) && !Bion::replaceFile(path, path + ".corrupt")) {
        // Quarantine failed: remove the invalid primary instead, so that a later writeFileAtomic()
        // cannot rotate its bytes over a valid <path>.bak. If that fails too (e.g. a locked file),
        // loading still falls back below: <path>.bak is only read here, never modified.
        static_cast<void>(Bion::removeFile(path));
    }
    if (tryLoad(path + ".bak", how)) return LoadStatus::RecoveredFromBackup;
    reset(fallback_seed);
    return LoadStatus::ResetToDefault;
}

} // namespace BioCore
