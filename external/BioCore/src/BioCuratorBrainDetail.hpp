// BioCore - BioCuratorBrainDetail.hpp: private record types of BioCuratorBrain.cpp (cell and
// tract tables of the canonical Curator preset, and the mutable brain state behind the pimpl).
// Not part of the public include/BioCore interface.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "BioCore/BioBlueprints.hpp"
#include "BioCore/BioCuratorBrain.hpp"
#include "BioCore/BioEngine.hpp"
#include "BioCore/BioTypes.hpp"

namespace BioCore {
namespace detail {

// ---- Cells ------------------------------------------------------------------------------------
enum class CuratorComp : uint8_t {
    TwoSeg = 2,    // soma + AIS
    ThreeSeg = 3,  // soma + dendrite + AIS
    FourSeg = 4    // soma + dendrite + AIS + axon bouton
};

struct CuratorCellSpec {
    const char* name;
    CellType type;
    CuratorModule module;
    CuratorComp comps;
    bool inhibitory;        // Dale class of every outgoing synapse
    double rate_target_hz;  // homeostatic target
    double kick_pA;         // background kick amplitude: ~1.4 x the 2 ms somatic threshold of the blueprint
    double base_hz;         // spontaneous (input-free) Poisson kick rate
};

inline constexpr std::size_t kN = kCuratorNeurons;

// Firing-rate targets: 5 Hz Pyr / MSN (and the thalamic relays), 18 Hz PV / FSI, 4 Hz VTA / DRN / SNc.
inline constexpr CuratorCellSpec kCuratorCells[kN] = {
    {"Flow_Tempo", CellType::Pyramidal_L2_3, CuratorModule::Flow, CuratorComp::ThreeSeg, false, 5.0, 325.0, 7.0},
    {"Flow_Pressure", CellType::Pyramidal_L2_3, CuratorModule::Flow, CuratorComp::ThreeSeg, false, 5.0, 325.0, 7.0},
    {"Flow_PV", CellType::Basket_PV, CuratorModule::Flow, CuratorComp::TwoSeg, true, 18.0, 125.0, 20.0},
    {"Flow_Adaptive", CellType::ThalamicReticular, CuratorModule::Flow, CuratorComp::ThreeSeg, true, 5.0, 195.0, 7.0},
    {"Str_D1_A", CellType::MSN_D1, CuratorModule::Striatum, CuratorComp::ThreeSeg, true, 5.0, 205.0, 6.0},
    {"Str_D1_B", CellType::MSN_D1, CuratorModule::Striatum, CuratorComp::ThreeSeg, true, 5.0, 205.0, 6.0},
    {"Str_D2_A", CellType::MSN_D2, CuratorModule::Striatum, CuratorComp::ThreeSeg, true, 5.0, 205.0, 6.0},
    {"Str_D2_B", CellType::MSN_D2, CuratorModule::Striatum, CuratorComp::ThreeSeg, true, 5.0, 205.0, 6.0},
    {"Str_FSI", CellType::FS_Striatal, CuratorModule::Striatum, CuratorComp::TwoSeg, true, 18.0, 145.0, 20.0},
    {"Assoc_Memory", CellType::Pyramidal_L2_3, CuratorModule::Striatum, CuratorComp::ThreeSeg, false, 5.0, 325.0, 7.0},
    {"Cortex_SkillShot", CellType::Pyramidal_L5_thick, CuratorModule::Tactical, CuratorComp::FourSeg, false, 5.0, 690.0, 7.0},
    {"Cortex_RedTarget", CellType::Pyramidal_L5_thick, CuratorModule::Tactical, CuratorComp::FourSeg, false, 5.0, 690.0, 7.0},
    {"Cortex_Defense", CellType::Pyramidal_L5_thick, CuratorModule::Tactical, CuratorComp::FourSeg, false, 5.0, 690.0, 7.0},
    {"Stage_Escalator_A", CellType::Pyramidal_L2_3, CuratorModule::Tactical, CuratorComp::ThreeSeg, false, 5.0, 325.0, 7.0},
    {"Stage_Escalator_B", CellType::Pyramidal_L2_3, CuratorModule::Tactical, CuratorComp::ThreeSeg, false, 5.0, 325.0, 7.0},
    {"Tactical_PV", CellType::Basket_PV, CuratorModule::Tactical, CuratorComp::TwoSeg, true, 18.0, 125.0, 20.0},
    {"VTA_DA_A", CellType::VTA_Dopamine, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 4.0, 200.0, 5.0},
    {"VTA_DA_B", CellType::VTA_Dopamine, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 4.0, 200.0, 5.0},
    {"DRN_5HT_A", CellType::Serotonergic_Raphe, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 4.0, 200.0, 5.0},
    {"DRN_5HT_B", CellType::Serotonergic_Raphe, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 4.0, 200.0, 5.0},
    {"LC_Salience_A", CellType::Dopaminergic_SNc, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 4.0, 510.0, 5.0},
    {"LC_Salience_B", CellType::Dopaminergic_SNc, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 4.0, 510.0, 5.0},
    {"GPi_Readout_A", CellType::Thalamocortical, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 5.0, 265.0, 6.0},
    {"GPi_Readout_B", CellType::Thalamocortical, CuratorModule::Neuromod, CuratorComp::ThreeSeg, false, 5.0, 265.0, 6.0},
};

// ---- Tracts -----------------------------------------------------------------------------------
// Tract classes: the lock marks the skeleton (sensory relay, E <-> I and output tracts).
enum TractFlag : uint8_t {
    TRACT_LOCK = 0x01,
    TRACT_ECB = 0x02     // excitatory onto a cell carrying the eCB cascade (retrograde LTD)
};

struct CuratorTract {
    uint8_t pre;
    uint8_t post;
    uint8_t contacts;   // synapses for the pair (multi-contact)
    uint8_t flags;      // TractFlag bits
    double weight;      // initial weight of every contact
};

inline constexpr double kWEE = 0.9;    // excitatory -> excitatory
inline constexpr double kWEI = 1.0;    // excitatory -> inhibitory
inline constexpr double kWIE = 0.8;    // inhibitory -> excitatory
inline constexpr double kWII = 0.6;    // inhibitory -> inhibitory
inline constexpr double kWNM = 0.6;    // neuromodulatory glutamate co-release / relay inputs

inline constexpr uint8_t kLock = TRACT_LOCK;
inline constexpr uint8_t kEcb = TRACT_ECB;

inline constexpr CuratorTract kCuratorTracts[] = {
    // M1 Flow Director (20)
    {0, 1, 2, kEcb, kWEE}, {1, 0, 2, kEcb, kWEE},
    {0, 2, 2, kLock, kWEI}, {1, 2, 2, kLock, kWEI}, {2, 0, 2, kLock, kWIE}, {2, 1, 2, kLock, kWIE},
    {0, 3, 2, kLock, kWEI}, {1, 3, 2, kLock, kWEI}, {3, 0, 2, kLock, kWIE}, {3, 1, 2, kLock, kWIE},
    // M1 -> M2 cortico-striatal (plastic) + feed-forward FSI and memory (24)
    {0, 4, 2, kEcb, kWEE}, {0, 5, 2, kEcb, kWEE}, {0, 6, 2, kEcb, kWEE}, {0, 7, 2, kEcb, kWEE},
    {1, 4, 2, kEcb, kWEE}, {1, 5, 2, kEcb, kWEE}, {1, 6, 2, kEcb, kWEE}, {1, 7, 2, kEcb, kWEE},
    {0, 8, 2, kLock, kWEI}, {1, 8, 2, kLock, kWEI}, {0, 9, 2, kEcb, kWEE}, {1, 9, 2, kEcb, kWEE},
    // M2 Striatum: FSI -> MSN (locked), D1 <-> D2 winner-take-all, pairs, memory hub (24)
    {8, 4, 2, kLock, kWII}, {8, 5, 2, kLock, kWII}, {8, 6, 2, kLock, kWII}, {8, 7, 2, kLock, kWII},
    {4, 6, 1, 0, kWII}, {4, 7, 1, 0, kWII}, {5, 6, 1, 0, kWII}, {5, 7, 1, 0, kWII},
    {6, 4, 1, 0, kWII}, {6, 5, 1, 0, kWII}, {7, 4, 1, 0, kWII}, {7, 5, 1, 0, kWII},
    {4, 5, 1, 0, kWII}, {5, 4, 1, 0, kWII}, {6, 7, 1, 0, kWII}, {7, 6, 1, 0, kWII},
    {9, 4, 1, kEcb, kWEE}, {9, 5, 1, kEcb, kWEE}, {9, 6, 1, kEcb, kWEE}, {9, 7, 1, kEcb, kWEE},
    // M2 -> M3: D1 disinhibition via Tactical_PV, D2 NoGo onto the escalators, memory -> cortex (14)
    {4, 15, 2, 0, kWII}, {5, 15, 2, 0, kWII},
    {6, 13, 1, 0, kWIE}, {6, 14, 1, 0, kWIE}, {7, 13, 1, 0, kWIE}, {7, 14, 1, 0, kWIE},
    {9, 10, 2, kEcb, kWEE}, {9, 11, 2, kEcb, kWEE}, {9, 12, 2, kEcb, kWEE},
    // M3 Tactical: E <-> PV skeleton, escalator pair, competing L5 columns (26)
    {10, 15, 2, kLock, kWEI}, {11, 15, 2, kLock, kWEI}, {12, 15, 2, kLock, kWEI},
    {15, 10, 2, kLock, kWIE}, {15, 11, 2, kLock, kWIE}, {15, 12, 2, kLock, kWIE},
    {15, 13, 1, kLock, kWIE}, {15, 14, 1, kLock, kWIE}, {13, 15, 1, kLock, kWEI}, {14, 15, 1, kLock, kWEI},
    {13, 14, 2, kEcb, kWEE}, {14, 13, 2, kEcb, kWEE},
    {10, 11, 1, kEcb, kWEE}, {10, 12, 1, kEcb, kWEE}, {11, 10, 1, kEcb, kWEE}, {11, 12, 1, kEcb, kWEE},
    {12, 10, 1, kEcb, kWEE}, {12, 11, 1, kEcb, kWEE},
    // M3 -> M2 cortico-striatal feedback (12)
    {10, 4, 1, kEcb, kWEE}, {10, 5, 1, kEcb, kWEE}, {10, 6, 1, kEcb, kWEE}, {10, 7, 1, kEcb, kWEE},
    {11, 4, 1, kEcb, kWEE}, {11, 5, 1, kEcb, kWEE}, {11, 6, 1, kEcb, kWEE}, {11, 7, 1, kEcb, kWEE},
    {12, 4, 1, kEcb, kWEE}, {12, 5, 1, kEcb, kWEE}, {12, 6, 1, kEcb, kWEE}, {12, 7, 1, kEcb, kWEE},
    // M4 pairs (12)
    {16, 17, 2, 0, kWNM}, {17, 16, 2, 0, kWNM}, {18, 19, 2, 0, kWNM}, {19, 18, 2, 0, kWNM},
    {20, 21, 2, 0, kWNM}, {21, 20, 2, 0, kWNM},
    // M4 inputs: striatum -> VTA (expected value), cortex -> VTA / DRN / LC (14)
    {4, 16, 1, 0, kWII}, {5, 17, 1, 0, kWII}, {6, 16, 1, 0, kWII}, {7, 17, 1, 0, kWII},
    {0, 16, 1, 0, kWNM}, {1, 17, 1, 0, kWNM},
    {9, 18, 1, 0, kWNM}, {9, 19, 1, 0, kWNM}, {12, 18, 1, 0, kWNM}, {12, 19, 1, 0, kWNM},
    {0, 20, 1, 0, kWNM}, {0, 21, 1, 0, kWNM}, {1, 20, 1, 0, kWNM}, {1, 21, 1, 0, kWNM},
    // Output tract into the GPi readout relays (locked, 20)
    {10, 22, 2, kLock, kWNM}, {10, 23, 2, kLock, kWNM}, {11, 22, 2, kLock, kWNM}, {11, 23, 2, kLock, kWNM},
    {12, 22, 2, kLock, kWNM}, {12, 23, 2, kLock, kWNM},
    {4, 22, 1, kLock, kWII}, {4, 23, 1, kLock, kWII}, {5, 22, 1, kLock, kWII}, {5, 23, 1, kLock, kWII},
    {13, 22, 1, kLock, kWNM}, {13, 23, 1, kLock, kWNM}, {14, 22, 1, kLock, kWNM}, {14, 23, 1, kLock, kWNM},
    // Thalamocortical relay loop (locked, 6)
    {22, 10, 1, kLock, kWNM}, {22, 11, 1, kLock, kWNM}, {22, 12, 1, kLock, kWNM},
    {23, 10, 1, kLock, kWNM}, {23, 11, 1, kLock, kWNM}, {23, 12, 1, kLock, kWNM},
    // Neuromodulatory co-release into M2 / memory / escalators (10)
    {16, 4, 1, 0, kWNM}, {16, 5, 1, 0, kWNM}, {17, 6, 1, 0, kWNM}, {17, 7, 1, 0, kWNM},
    {18, 9, 1, 0, kWNM}, {19, 9, 1, 0, kWNM},
    {20, 13, 1, 0, kWNM}, {20, 14, 1, 0, kWNM}, {21, 13, 1, 0, kWNM}, {21, 14, 1, 0, kWNM},
    // M1 -> M3 flow pressure onto the escalators, M3 -> M1 feedback, I <-> I in M1 (12)
    {0, 13, 2, kEcb, kWEE}, {0, 14, 2, kEcb, kWEE}, {1, 13, 2, kEcb, kWEE}, {1, 14, 2, kEcb, kWEE},
    {2, 3, 1, kLock, kWII}, {3, 2, 1, kLock, kWII}, {12, 0, 1, kEcb, kWEE}, {12, 1, 1, kEcb, kWEE},
    // Thalamic relay -> M1 sensory tract (locked) and feed-forward inhibition (6)
    {22, 0, 1, kLock, kWNM}, {22, 1, 1, kLock, kWNM}, {23, 0, 1, kLock, kWNM}, {23, 1, 1, kLock, kWNM},
    {22, 2, 1, kLock, kWEI}, {23, 2, 1, kLock, kWEI},
    // Escalators <-> L5 columns and memory -> escalators (16)
    {13, 10, 1, kEcb, kWEE}, {13, 11, 1, kEcb, kWEE}, {13, 12, 1, kEcb, kWEE},
    {14, 10, 1, kEcb, kWEE}, {14, 11, 1, kEcb, kWEE}, {14, 12, 1, kEcb, kWEE},
    {10, 13, 1, kEcb, kWEE}, {10, 14, 1, kEcb, kWEE}, {11, 13, 1, kEcb, kWEE}, {11, 14, 1, kEcb, kWEE},
    {12, 13, 1, kEcb, kWEE}, {12, 14, 1, kEcb, kWEE},
    {9, 13, 2, kEcb, kWEE}, {9, 14, 2, kEcb, kWEE},
};

inline constexpr std::size_t kCuratorTractCount = sizeof(kCuratorTracts) / sizeof(kCuratorTracts[0]);

constexpr uint32_t curatorTractSynapses() noexcept {
    uint32_t n = 0;
    for (const CuratorTract& t : kCuratorTracts) n += t.contacts;
    return n;
}
static_assert(curatorTractSynapses() == kCuratorInitialSynapses, "Curator preset must have 216 synapses");

// Sprouting is allowed on M1 -> M2, M2 <-> M2 and M2 -> M3 pairs only.
constexpr bool curatorSproutAllowed(CuratorModule pre, CuratorModule post) noexcept {
    return (pre == CuratorModule::Flow && post == CuratorModule::Striatum) ||
           (pre == CuratorModule::Striatum && post == CuratorModule::Striatum) ||
           (pre == CuratorModule::Striatum && post == CuratorModule::Tactical);
}

// ---- Mutable state behind BioCuratorBrain -----------------------------------------------------
inline constexpr uint32_t kMaxSproutsPerConsolidation = 4;
inline constexpr uint32_t kMaxContactsPerPair = 3;
inline constexpr std::size_t kMaxNeuromodTargets = 64;
// Rolling readout window (40 x 5 ms = exactly one nominal 200 ms tick) and one-shot flag holds.
inline constexpr uint32_t kReadoutBins = kCuratorReadoutBins;
inline constexpr double kReadoutBin_ms = kCuratorReadoutBin_ms;
inline constexpr std::size_t kFlagHoldSlots = kCuratorFlagBits;
static_assert(static_cast<double>(kReadoutBins) * kReadoutBin_ms == kCuratorTick_ms, "window must span one tick");
static_assert(kReadoutBins <= 64u, "the window bit mask is a uint64_t");

struct CuratorState {
    explicit CuratorState(const BioEngineConfig& cfg) : engine(cfg) {}

    BioEngine engine;
    uint64_t seed = 0;
    std::array<BuiltCell, kN> cells{};
    std::array<uint32_t, kN> pre_seg{};
    std::array<uint32_t, kN> post_seg{};
    // Deterministic LIFO free lists of the preallocated pool (Exc: AMPA + NMDA, Inh: GABA-A slots).
    std::array<uint32_t, kCuratorMaxSynapses> free_exc{};
    std::array<uint32_t, kCuratorMaxSynapses> free_inh{};
    uint32_t n_free_exc = 0;
    uint32_t n_free_inh = 0;
    // Volume-transmission targets (dopamine never reaches the LC_Salience somata N20 / N21).
    std::array<uint32_t, kMaxNeuromodTargets> da_targets{};
    std::array<uint32_t, kMaxNeuromodTargets> ht_targets{};
    uint32_t n_da_targets = 0;
    uint32_t n_ht_targets = 0;
    std::array<uint32_t, kMaxNeuromodTargets> ecb_segments{};
    uint32_t n_ecb_segments = 0;
    // Background drive: per-step Poisson kick probability and remaining kick steps per neuron.
    std::array<double, kN> kick_p{};
    std::array<uint32_t, kN> kick_left{};
    // Spike detection and per-tick statistics.
    std::array<uint8_t, kN> above{};
    std::array<uint32_t, kN> tick_spikes{};
    std::array<uint32_t, kN> slow_spikes{};
    uint64_t last_slow_step = 0;
    // Rolling 200 ms biological readout window (fixed size, never allocates). win_head is the bin
    // being filled; it advances before the fast step that starts a new 5 ms bin, so after any
    // whole number of 5 ms the 40 bins hold exactly the latest 200 ms. Saturating counts.
    uint32_t win_head = 0;
    double win_bin_elapsed_ms = 0.0;   // biological time already in the head bin
    double win_total_ms = 0.0;         // biological time covered by the window (<= 200 ms)
    std::array<std::array<uint8_t, kReadoutBins>, kN> win_bin_spikes{};
    // Remaining biological hold (ms) of the one-shot flags REWARD / PUNISH / STAGE_CLEARED / LIFE_LOST.
    std::array<double, kFlagHoldSlots> flag_hold_ms{};
    // Neuromodulator pools (mM) and normalized noradrenaline.
    double da_mM = 0.0;
    double ht_mM = 0.0;
    double ne_level = 0.0;
    // Conservation reference.
    std::array<double, 4> total0{};
    double worst_err = 0.0;
    uint64_t ticks = 0;
    uint64_t consolidations = 0;
    CuratorStepResult last{};
    // Consolidation scratch (allocation-free selection of sprout candidates).
    std::array<double, kN * kN> sprout_score{};
};

} // namespace detail
} // namespace BioCore
