// BioCore - BioBlueprints.hpp: factory builders for the 11 Stage 1 cell types, ported and
// cleaned from the BioNeuronStudio calibrated neuron library.
//
// Blueprint fixes relative to the upstream library:
//   1. single homeostasis block per cell (MOD_CA_LEAK density 0.001, no 0.08 duplicates);
//   2. no MOD_AXON_NAV12 on somata (serotonergic cells use the Serotonergic_Raphe template);
//   3. no duplicate HCN2 / T-type Ca2+ entries;
//   4. never NALCN in the AIS; AIS Nav density clamped to [110, 300] channels/um^2.
#pragma once

#include "BioCore/BioTypes.hpp"

#include <array>
#include <cstdint>

namespace BioCore {

class BioEngine;

enum class CellType : uint8_t {
    Pyramidal_L5_thick = 0,
    Pyramidal_L2_3,
    Basket_PV,
    FS_Striatal,
    MSN_D1,
    MSN_D2,
    Dopaminergic_SNc,
    VTA_Dopamine,
    Serotonergic_Raphe,
    Thalamocortical,
    ThalamicReticular
};
inline constexpr int kCellTypeCount = 11;

struct BlueprintPlacement {
    Vec3 origin{};
    double V_init_mV = -70.0;
    bool with_ais = true;
    bool with_dendrite = true;
    bool with_axon_bouton = true;
};

// Segment indices of a built cell (kInvalidIndex when a compartment was not requested).
struct BuiltCell {
    uint32_t neuron = kInvalidIndex;
    uint32_t soma = kInvalidIndex;
    uint32_t dendrite = kInvalidIndex;
    uint32_t ais = kInvalidIndex;
    uint32_t bouton = kInvalidIndex;
};

const char* cellTypeName(CellType type) noexcept;

// Adds one neuron of the given type to an engine that has not been finalized yet.
BuiltCell buildCell(BioEngine& engine, CellType type, const BlueprintPlacement& placement);

// Clamp an AIS Nav density into the AIS design window.
constexpr double clampAisNavDensity(double density) noexcept {
    return density < kAisNavDensityMin ? kAisNavDensityMin
         : (density > kAisNavDensityMax ? kAisNavDensityMax : density);
}

} // namespace BioCore
