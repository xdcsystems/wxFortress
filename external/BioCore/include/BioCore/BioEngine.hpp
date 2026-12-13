// BioCore - BioEngine.hpp: synchronous, deterministic, single-threaded 3-rate engine.
//
//   fast   (dt_fast = 0.025 ms default, 0.05 ms coarse): gating + currents (kernels),
//          explicit gap junctions, O(N) Hines Crank-Nicolson (Rannacher BE smoothing at
//          t = 0, stimulus edges and flagged conductance jumps), implicit SG molar axial
//          ion transport, active-synapse bouton/release/cleft update, delay wheel.
//   medium (0.5 ms, every 20 / 10 fast steps): RRP refill, spine Ca2+ from the exact fast
//          I_Ca accumulator, spine Ca running average, inactive bouton relaxation,
//          optional ECS bath relaxation, medium kernels.
//   slow   (25 ms, every 1000 / 500 fast steps): slow kernels and synapse plasticity hook.
//
// 120 Hz pacing: advanceGameTick() runs an integer Bresenham schedule ([334, 333, 333] at
// 0.025 ms, [167, 167, 166] at 0.05 ms) so 3 game ticks are exactly 25 ms of biological time.
// The persistent fast_step_counter is never reset at game tick boundaries.
//
// Stage 2 (all off / neutral by default, so Stage 1 networks run bit-identically):
//   * allocation-free dynamic synapse pool: syn_enabled mask, retireSynapse() (exact Ca2+
//     return), rebindSynapse(), reverse gather CSR (post segment -> synapses);
//   * presynaptic release_scale (retrograde eCB-LTD) applied to the vesicle fusion rate;
//   * per-segment ionic constant currents (setConstantCurrent) that never grow the stimulus list;
//   * synapse_medium kernel hook and the engine-owned PlasticitySoA;
//   * bit-exact engine snapshots (state, counters, BioRng, DelayWheel, smoothing flag).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "BioCore/BioMath.hpp"
#include "BioCore/BioModifiers.hpp"
#include "BioCore/BioSolvers.hpp"
#include "BioCore/BioTypes.hpp"

namespace BioCore {

struct BioEngineConfig {
    double dt_fast_ms = kDtFastDefault_ms;
    BioConstantsProfile profile = BioConstantsProfile::CODATA2018;
    double temperature_K = kTemp37K;
    uint64_t seed = 0x5EED5EED5EED5EEDULL;
    double axial_resistivity_OhmCm = kAxialResistivity_OhmCm;
    double specific_capacitance_pF_per_um2 = kSpecificCapacitance_pF_per_um2;
    bool rannacher_smoothing = true;
    bool axial_ion_transport = true;
    bool gate_tables = true;            // Rush-Larsen voltage lookup tables (false: exact formulas)
    bool ecs_bath_relaxation = false;   // open-system ECS relaxation (off for conservation tests)
    double ecs_bath_tau_ms = 2000.0;
    // Stage 2 conservative alternative to the bath: a finite, well-mixed extracellular reservoir
    // (the bulk tissue ECS, um^3; 0 = off) that every extracellular shell exchanges with at the
    // medium tier with time constant ecs_reservoir_tau_ms. The reservoir is part of totalAmount(),
    // so the system stays closed and every species exactly conserved.
    double ecs_reservoir_volume_um3 = 0.0;
    double ecs_reservoir_tau_ms = 500.0;
    double max_synaptic_delay_ms = 20.0;
    uint32_t delay_slot_capacity = 8;   // initial events per delay-wheel slot (grows on demand)
};

struct SegmentSpec {
    uint8_t segment_type = SEG_TYPE_SOMA;
    double length_um = 0.0;  // 0 -> sphere
    double radius_um = 10.0;
    Vec3 position{};
    Vec3 direction{0.0, 1.0, 0.0};
    double V_init_mV = -70.0;
    std::array<double, kIonCount> intra = kRestIntra;
    std::array<double, kIonCount> extra = kRestExtra;
    double ATP_mM = kAtpRest_mM;
};

struct SynapseSpec {
    uint32_t pre_seg = 0;
    uint32_t post_seg = 0;
    uint8_t type = SYNAPSE_TYPE_CHEMICAL;
    uint8_t nt = NT_GLUTAMATE;
    double weight = 1.0;
    double delay_ms = 1.0;
    double RRP_max = 10.0;
    double RRP_recovery_per_ms = 1.0 / 800.0;
    double tau_clearance_ms = kCleftTauGlu_ms;
    double g_gap_nS = 0.0;   // electrical synapses only
};

struct CurrentStimulus {
    uint32_t segment = 0;
    double amplitude_pA = 0.0;   // positive = depolarising (inward) injection
    double start_ms = 0.0;
    double end_ms = 0.0;         // exclusive
};

class BioEngine {
public:
    explicit BioEngine(const BioEngineConfig& config = BioEngineConfig{});

    // ---- Construction (before finalize) -----------------------------------
    uint32_t addNeuron(uint8_t neuron_type = 0);
    uint32_t addSegment(uint32_t neuron, const SegmentSpec& spec);
    uint32_t connect(uint32_t seg_a, uint32_t seg_b, bool is_intracellular = true);
    uint32_t addModifier(uint32_t seg, uint8_t type, double density,
                         std::initializer_list<double> state = {},
                         uint32_t bound_synapse = kInvalidIndex);
    uint32_t addSynapse(const SynapseSpec& spec);
    // Builds CSR/SoA layouts and the Hines ordering. Returns false and sets lastError().
    bool finalize();

    bool finalized() const noexcept { return finalized_; }
    const std::string& lastError() const noexcept { return error_; }

    // ---- Configuration -----------------------------------------------------
    void setKernelTable(const ModifierKernelTable& table) { kernels_ = table; }
    const ModifierKernelTable& kernelTable() const noexcept { return kernels_; }
    // Change dt_fast (e.g. 0.025 <-> 0.05 ms): recomputes delay ticks, tier ratios and pacer.
    bool setDtFast(double dt_ms);
    double dtFast() const noexcept { return dt_fast_; }
    const BioConstants& constants() const noexcept { return k_; }
    const BioEngineConfig& config() const noexcept { return cfg_; }

    // ---- Stimuli ----------------------------------------------------------
    void addCurrentStimulus(uint32_t seg, double amplitude_pA, double start_ms, double duration_ms);
    // Removes every timed stimulus (keeps the list capacity: no allocation on the next add).
    void clearCurrentStimuli() noexcept;
    // Constant injected current per segment (pA, inward positive), added to the timed stimuli on
    // every fast step. A changed value is a stimulus edge (Rannacher smoothing on the next step).
    // Unlike the (non-ionic) timed stimuli it is an ionic tonic drive: a depolarizing value is
    // carried by Na+ entering from the segment's extracellular shell, a hyperpolarizing one by K+
    // leaving into it, so a sustained drive reaches a pump-balanced steady state in a closed system
    // and every species stays exactly conserved.
    bool setConstantCurrent(uint32_t seg, double current_pA) noexcept;
    double constantCurrent(uint32_t seg) const noexcept { return seg < I_const_.size() ? I_const_[seg] : 0.0; }
    void clearConstantCurrents() noexcept;
    void injectIon(uint32_t seg, int ion, double amount_mM, bool extracellular);
    void injectLigand(uint32_t seg, int nt, double amount_mM, bool intracellular);

    // ---- Integration -------------------------------------------------------
    void stepFast();
    void run(uint64_t fast_steps);
    // One 120 Hz game tick; returns the number of fast steps executed.
    uint32_t advanceGameTick();
    uint32_t stepsForGameTick(uint64_t game_tick) const noexcept;

    // ---- Observation ------------------------------------------------------
    std::size_t segmentCount() const noexcept { return hot_.count; }
    std::size_t neuronCount() const noexcept { return neurons_.size(); }
    std::size_t synapseCount() const noexcept { return syn_.count; }
    std::size_t modifierCount() const noexcept { return mods_.count; }
    double timeMs() const noexcept { return t_ms_; }
    uint64_t fastStepCounter() const noexcept { return fast_step_counter_; }
    uint64_t gameTick() const noexcept { return game_tick_; }
    uint64_t mediumStepCount() const noexcept { return medium_steps_; }
    uint64_t slowStepCount() const noexcept { return slow_steps_; }
    uint32_t mediumRatio() const noexcept { return medium_ratio_; }
    uint32_t slowRatio() const noexcept { return slow_ratio_; }

    double V(uint32_t seg) const noexcept { return hot_.V_m[seg]; }
    double intra(uint32_t seg, int ion) const noexcept { return hot_.intra(seg, ion); }
    double extra(uint32_t seg, int ion) const noexcept { return hot_.extra(seg, ion); }
    double ATP(uint32_t seg) const noexcept { return cold_[seg].ATP_level; }

    // Total amount (mM * um^3) of an ion species: sum_i (Vol_i c_in + Vol_ex_i c_ex).
    double totalAmount(int ion) const noexcept;
    // Conserved total (Stage 2): totalAmount plus, for Ca2+, the Ca-buffer bound pool and the ER
    // store (kErVolumeFraction * vol * ER_Ca2), the two intracellular reservoirs the kernels move
    // Ca2+ into. Exact under every Stage 1 / Stage 2 kernel with the ECS bath relaxation off.
    double conservedAmount(int ion) const noexcept;
    double reservoirConcentration(int ion) const noexcept {
        return ion >= 0 && ion < kIonCount ? reservoir_[static_cast<std::size_t>(ion)] : 0.0;
    }
    bool hasNonFinite() const noexcept;

    // Direct state access for tests, blueprints and the game bridge.
    SegmentHotSoA& hot() noexcept { return hot_; }
    const SegmentHotSoA& hot() const noexcept { return hot_; }
    std::vector<SegmentCold>& cold() noexcept { return cold_; }
    const std::vector<SegmentCold>& cold() const noexcept { return cold_; }
    ModifierPoolCSR& modifiers() noexcept { return mods_; }
    const ModifierPoolCSR& modifiers() const noexcept { return mods_; }
    SynapseHotCSR& synapses() noexcept { return syn_; }
    const SynapseHotCSR& synapses() const noexcept { return syn_; }
    const HinesTopology& topology() const noexcept { return topo_; }
    const DelayWheel& delayWheel() const noexcept { return wheel_; }
    uint32_t neuronSoma(uint32_t neuron) const noexcept {
        return neuron < neurons_.size() ? neurons_[neuron].soma : kInvalidIndex;
    }
    PlasticitySoA& plasticity() noexcept { return plastic_; }
    const PlasticitySoA& plasticity() const noexcept { return plastic_; }

    // ---- Stage 2 dynamic synapse pool (call between fast steps, never from a kernel) -----------
    // Every operation is allocation-free and rebuilds the reverse gather CSR.
    bool setSynapseEnabled(uint32_t s, bool enabled) noexcept;
    // Prunes a chemical synapse: returns the bouton Ca2+ excess (bouton_Ca - rest) * V_bouton
    // exactly to the extracellular shell of its presynaptic segment, resets bouton Ca2+, cleft,
    // spine current accumulator and receptor activation, cancels in-flight transmitter and
    // disables the slot.
    bool retireSynapse(uint32_t s) noexcept;
    // Moves a chemical synapse slot to a new pre/post pair: updates pre_seg / post_seg / delay /
    // weight, re-binds its receptors to new_post (mods_.segment), rebuilds the per-segment
    // modifier view (type_begin is unchanged) and resets the slot to a fresh synapse (full RRP,
    // resting bouton and spine, receptors at their default state). The enabled flag is kept.
    bool rebindSynapse(uint32_t s, uint32_t new_pre, uint32_t new_post, double weight, double delay_ms) noexcept;
    std::size_t enabledSynapseCount() const noexcept { return syn_.gather_count; }

    // ---- Stage 2 serialization hooks ------------------------------------------------------------
    std::array<uint64_t, 4> rngState() const noexcept {
        return {rng_.s[0], rng_.s[1], rng_.s[2], rng_.s[3]};
    }
    void setRngState(const std::array<uint64_t, 4>& st) noexcept {
        for (std::size_t i = 0; i < 4; ++i) rng_.s[i] = st[i];
    }
    bool forceSmoothingPending() const noexcept { return force_smoothing_; }
    BioRng& rng() noexcept { return rng_; }
    // Appends a little-endian f64 snapshot of every dynamic quantity (segments, modifiers,
    // synapses, stimuli, constant currents, DelayWheel, PlasticitySoA, clocks, BioRng and the
    // smoothing flag) to `out`.
    void captureEngineSnapshot(std::vector<uint8_t>& out) const;
    // Restores a snapshot taken from an engine built the same way (same counts and mechanism
    // types). Everything is validated first (sizes, finiteness, index bounds); on failure the
    // engine is left unchanged and false is returned.
    bool restoreEngineSnapshot(const uint8_t* data, std::size_t size);

private:
    struct NeuronRecord {
        uint8_t type = 0;
        uint32_t soma = kInvalidIndex;
    };
    struct PendingModifier {
        uint32_t seg;
        uint8_t type;
        double density;
        std::array<double, kMaxStateVars> state;
        uint32_t synapse;
    };

    void recomputeRates();
    bool runKernels(Tier tier, double dt_ms);
    void refreshGhkCache() noexcept;
    void updateActiveSynapsesFast();
    void deliverDelayedTransmitter();
    void mediumTier();
    void slowTier();
    KernelContext makeContext(Tier tier, double dt_ms);
    void boutonStep(uint32_t s, double dt_ms, bool allow_release);
    void rebuildSegmentIndex() noexcept;
    void rebuildGatherIndex() noexcept;
    void returnBoutonCalcium(uint32_t s) noexcept;
    bool transferSnapshot(const uint8_t* data, std::size_t size, bool apply);
    // Per-presynaptic-segment terms shared by every synapse of a bouton within one update
    // pass (V_b and the Cav2.1 steady states depend only on the presynaptic segment).
    struct BoutonPre { double V_b, m_inf, h_inf, B_plus, B_minus; };   // B(+-u), u = 2 F V_b / RT
    const BoutonPre& boutonPre(uint32_t pre) noexcept;
    // Relaxation factors of the bouton Cav2.1 gates and Ca2+ clearance for one step size.
    struct BoutonDecay { double dt = -1.0, m = 0.0, h = 0.0, ca = 0.0; };
    const BoutonDecay& boutonDecay(double dt_ms) noexcept;

    BioEngineConfig cfg_;
    BioConstants k_;
    double dt_fast_ = kDtFastDefault_ms;
    uint32_t medium_ratio_ = 20;
    uint32_t slow_ratio_ = 1000;
    uint32_t pacer_steps_per_period_ = 1000;

    bool finalized_ = false;
    std::string error_;

    // Construction staging.
    std::vector<NeuronRecord> neurons_;
    std::vector<SegmentSpec> seg_specs_;
    std::vector<uint32_t> seg_neuron_;
    std::vector<IntraEdge> edges_;
    std::vector<PendingModifier> pending_mods_;
    std::vector<SynapseSpec> syn_specs_;

    // Runtime state.
    SegmentHotSoA hot_;
    std::vector<SegmentCold> cold_;
    ModifierPoolCSR mods_;
    SynapseHotCSR syn_;
    HinesTopology topo_;
    HinesWorkspace ws_;
    DelayWheel wheel_;
    ModifierKernelTable kernels_;
    BioRng rng_;
    AlignedBuffer<double> C_m_;   // pF, segment-indexed
    AlignedBuffer<double> sg_B_;       // per-edge Bernoulli terms: [Bp1 | Bm1 | Bp2 | Bm2] x n
    AlignedBuffer<double> ghk_cache_;  // per-segment Bernoulli cache (kGhkCacheStride per segment)
    GateTableCache gate_tables_;     // per-engine Rush-Larsen lookup tables (dt keyed)
    PlasticitySoA plastic_;
    AlignedBuffer<double> I_const_;          // pA per segment (constant injected currents)
    std::array<double, kIonCount> reservoir_{};   // ECS reservoir concentrations (mM), Stage 2
    AlignedBuffer<uint32_t> seg_cursor_;     // scratch for the per-segment modifier view
    AlignedBuffer<uint32_t> gather_cursor_;  // scratch for the reverse gather CSR
    std::vector<CurrentStimulus> stimuli_;
    std::vector<uint8_t> stim_active_;
    std::vector<uint32_t> gap_synapses_;
    std::vector<uint8_t> syn_was_active_;
    std::vector<BoutonPre> bouton_pre_;          // per segment, valid when bouton_epoch_[seg] == bouton_epoch_now_
    std::vector<uint64_t> bouton_epoch_;
    uint64_t bouton_epoch_now_ = 1;
    std::array<BoutonDecay, 2> bouton_decay_{};
    int bouton_decay_next_ = 0;
    // Per-synapse cleft clearance factor exp(-dt_fast / tau_clearance), keyed on the tau and
    // dt it was computed for (tau_clearance stays writable through synapses()).
    std::vector<double> clear_tau_key_;
    std::vector<double> clear_decay_;
    double clear_dt_key_ = -1.0;

    double t_ms_ = 0.0;
    uint64_t fast_step_counter_ = 0;
    uint64_t game_tick_ = 0;
    uint64_t medium_steps_ = 0;
    uint64_t slow_steps_ = 0;
    bool force_smoothing_ = true;  // t = 0
};

} // namespace BioCore
