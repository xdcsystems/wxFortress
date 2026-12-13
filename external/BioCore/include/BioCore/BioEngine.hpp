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
    double max_synaptic_delay_ms = 20.0;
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
