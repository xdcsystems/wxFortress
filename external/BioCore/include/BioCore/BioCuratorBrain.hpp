// BioCore - BioCuratorBrain.hpp: the Stage 2 Curator microcircuit (24 neurons / 72 segments /
// 216 initial synapses, pool of kCuratorMaxSynapses = 384) with early -> late plasticity,
// retrograde eCB-LTD, homeostatic scaling, iSTDP, structural plasticity and atomic .bion v15
// persistence. Synchronous and deterministic: one stepSync() call advances bio_duration_ms of
// biological time (1:1 real time for the 5 Hz Curator tick: 200 ms = 4000 fast steps at 0.05 ms)
// on the calling thread.
//
// Modules (paired neurons for pair synchrony and fault tolerance):
//   M1 Flow Director  N0 Flow_Tempo, N1 Flow_Pressure (L2/3), N2 Flow_PV (Basket),
//                     N3 Flow_Adaptive (ThalamicReticular)
//   M2 Striatum       N4/N5 Str_D1_A/B (MSN_D1), N6/N7 Str_D2_A/B (MSN_D2), N8 Str_FSI,
//                     N9 Assoc_Memory (L2/3)
//   M3 Tactical       N10 Cortex_SkillShot, N11 Cortex_RedTarget, N12 Cortex_Defense (L5 thick),
//                     N13/N14 Stage_Escalator_A/B (L2/3), N15 Tactical_PV (Basket)
//   M4 Neuromod       N16/N17 VTA_DA_A/B, N18/N19 DRN_5HT_A/B (Raphe), N20/N21 LC_Salience_A/B
//                     (Dopaminergic_SNc pacemaker surrogate, never a dopamine target),
//                     N22/N23 GPi_Readout_A/B (Thalamocortical relay)
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "BioCore/BionCodec.hpp"
#include "BioCore/BioEngine.hpp"

namespace BioCore {

inline constexpr uint32_t kCuratorNeurons = 24;
inline constexpr uint32_t kCuratorSegments = 72;
inline constexpr uint32_t kCuratorInitialSynapses = 216;
inline constexpr uint32_t kCuratorSpareExc = 120;
inline constexpr uint32_t kCuratorSpareInh = 48;
inline constexpr uint32_t kCuratorMaxSynapses = 384;
inline constexpr double kCuratorTick_ms = 200.0;
inline constexpr double kCuratorDtFast_ms = 0.05;
inline constexpr uint64_t kCuratorDefaultSeed = 0xC0A7E5EEDull;
// Scale-invariant readout: a rolling window of the latest 200 ms of biological time (40 bins of
// 5 ms), whatever bio_duration_ms one stepSync() call advances (200 / 100 / 50 / 25 ms tiers).
inline constexpr uint32_t kCuratorReadoutBins = 40;
inline constexpr double kCuratorReadoutBin_ms = 5.0;
// One-shot CuratorInput::flags stay active for this much biological time (one nominal tick).
inline constexpr double kCuratorFlagHold_ms = kCuratorTick_ms;
inline constexpr uint32_t kCuratorFlagBits = 4;

enum class CuratorModule : uint8_t { Flow = 0, Striatum = 1, Tactical = 2, Neuromod = 3 };

enum class Neuromodulator : uint8_t { None = 0, Dopamine = 1, Serotonin = 2, Noradrenaline = 3, Endocannabinoid = 4 };
enum class ProtocolVote : uint8_t { Neutral = 0, Escalate = 1, Stabilize = 2 };
enum class RobotTactic : uint8_t { Hold = 0, SkillShot = 1, RedPriority = 2 };
enum class LoadStatus : uint8_t { LoadedV15 = 0, MigratedV14 = 1, RecoveredFromBackup = 2, ResetToDefault = 3 };

// CuratorInput::flags bits. A set bit (re)arms a hold of kCuratorFlagHold_ms of biological time,
// so the phasic burst / pause it drives lasts 200 ms whether it is seen by one 200 ms stepSync()
// or by eight 25 ms ones (bit b of the flag byte is hold slot b: REWARD 0 .. LIFE_LOST 3).
enum CuratorFlag : uint8_t {
    CURATOR_FLAG_REWARD = 0x01,        // phasic reward (VTA burst)
    CURATOR_FLAG_PUNISH = 0x02,        // negative outcome (VTA pause)
    CURATOR_FLAG_STAGE_CLEARED = 0x04,
    CURATOR_FLAG_LIFE_LOST = 0x08
};

// Game -> Curator observation for one tick. Values are clamped on use.
struct CuratorInput {
    double brick_break_rate = 0.0;     // bricks / s (0 .. 20)
    double resonance_norm = 0.0;       // 0 .. 1
    double dry_bounce_pressure = 0.0;  // 0 .. 1
    double breach_impulse = 0.0;       // 0 .. 1
    double skill_shot_impulse = 0.0;   // 0 .. 1
    double record_gap_norm = 0.0;      // 0 .. 1 (distance to the record)
    uint32_t stage_index = 0;
    uint8_t flags = 0;                 // CuratorFlag bits
};

// Readout of one stepSync(). total_spikes counts the somatic spikes of that call only; every other
// spike-based field is read from the rolling 200 ms window (scale-invariant across the tiers).
struct CuratorStepResult {
    uint32_t total_spikes = 0;
    double mean_firing_rate_hz = 0.0;  // over the rolling window (0 before any biological time ran)
    double synchrony_index = 0.0;      // 0 .. 1, coincidence over the paired pools
    double max_conservation_err = 0.0; // worst relative Na/K/Ca/Cl amount error since reset
    Neuromodulator dominant_modulator = Neuromodulator::None;
    ProtocolVote protocol_vote = ProtocolVote::Neutral;
    RobotTactic robot_tactic = RobotTactic::Hold;
    double stage_pressure_bias = 0.0;  // -1 (stabilize) .. +1 (escalate)
    bool trigger_slowmo_salience = false;
    double da_level = 0.0;             // normalized levels: c / (c + tonic reference), 0 .. 1
    double serotonin_level = 0.0;
    double ecb_level = 0.0;
    double ne_level = 0.0;
};

struct ConsolidationStats {
    uint32_t captured_synapses = 0;
    uint32_t pruned_synapses = 0;
    uint32_t sprouted_synapses = 0;
    uint32_t active_synapses = 0;
};

namespace detail {
struct CuratorState;
}

class BioCuratorBrain {
public:
    explicit BioCuratorBrain(uint64_t seed = kCuratorDefaultSeed);
    ~BioCuratorBrain();
    BioCuratorBrain(const BioCuratorBrain&) = delete;
    BioCuratorBrain& operator=(const BioCuratorBrain&) = delete;

    // Rebuilds the canonical preset (topology, weights, rest state) with a fresh engine.
    void reset(uint64_t seed);

    // Advances bio_duration_ms of biological time (rounded to whole fast steps). Allocation-free
    // after the first tick. The flag holds and the 200 ms readout window carry over between calls,
    // so 8 x 25 ms (or 4 x 50, 2 x 100) with the flags on the first call only reproduce 1 x 200 ms
    // exactly (same kicks, same RNG draws). The holds drain by the time actually stepped, and a hold
    // that runs out inside a call splits it there, so any call equals the shorter calls it spans.
    CuratorStepResult stepSync(double bio_duration_ms, const CuratorInput& in, double dt_fast_ms = kCuratorDtFast_ms);

    // Synaptic tagging and capture, early-phase decay, pruning and sprouting over
    // bio_duration_ms of offline time. Never runs inside a fast step; allocation-free.
    ConsolidationStats consolidateStep(double bio_duration_ms);

    // .bion v15 image (v14 body + trailing extension block with crc32c), written atomically.
    bool saveAtomic(const std::string& path) const;
    // Loads and validates a .bion file (v15 bit-exact, v14 migration); quarantines a corrupt file
    // as <path>.corrupt, falls back to <path>.bak, else resets to the canonical preset.
    LoadStatus loadValidated(const std::string& path, uint64_t fallback_seed);

    // Serialization without files.
    bool encodeImage(std::vector<uint8_t>& out) const;
    bool decodeImage(const uint8_t* data, std::size_t size, LoadStatus& status);
    // The v14 view of the current state (no extension block).
    Bion::BionDocument exportDocument() const;

    // ---- Observation ----------------------------------------------------------------------------
    const BioEngine& engine() const noexcept;
    BioEngine& engine() noexcept;
    uint64_t seed() const noexcept;
    uint64_t tickCount() const noexcept;
    std::size_t activeSynapses() const noexcept;
    uint32_t freeExcitatorySlots() const noexcept;
    uint32_t freeInhibitorySlots() const noexcept;
    uint32_t somaSegment(uint32_t neuron) const noexcept;
    uint32_t preSegment(uint32_t neuron) const noexcept;    // bouton if present, else AIS
    uint32_t postSegment(uint32_t neuron) const noexcept;   // dendrite if present, else soma
    CuratorModule moduleOf(uint32_t neuron) const noexcept;
    bool isInhibitory(uint32_t neuron) const noexcept;
    double pCreb(uint32_t neuron) const noexcept;           // transcription signal of the soma
    uint32_t lastTickSpikes(uint32_t neuron) const noexcept; // somatic spikes of the last stepSync
    uint32_t windowSpikes(uint32_t neuron) const noexcept;   // somatic spikes of the last 200 ms window
    double readoutWindowMs() const noexcept;                 // biological time in the window (<= 200 ms)
    double flagHoldMs(uint32_t bit) const noexcept;          // remaining hold of flag bit 0 .. 3
    double worstConservationError() const noexcept;        // relative, since reset / load
    double conservationErrorNow() const noexcept;
    // Synapse-wise effective weight w_eff = clamp(w_late + dw_early, w_min, w_max) of a live slot.
    double effectiveWeight(uint32_t s) const noexcept;

private:
    std::unique_ptr<detail::CuratorState> st_;
};

const char* curatorNeuronName(uint32_t neuron) noexcept;

} // namespace BioCore
